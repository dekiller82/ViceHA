//! The installer's own small MQTT client: "Test connection" logs in once the way the plugin will, and "Add the
//! device to Home Assistant" publishes the same retained discovery messages the plugin sends when the game runs, so
//! the GTA VI device and its entities exist before the game was ever started (they show as unavailable until then).

use crate::install::Settings;
use std::io::{Read, Write};
use std::net::{TcpStream, ToSocketAddrs};
use std::time::{Duration, Instant};

fn put_str(b: &mut Vec<u8>, s: &str) {
    b.extend_from_slice(&(s.len() as u16).to_be_bytes());
    b.extend_from_slice(s.as_bytes());
}

fn remaining_length(mut n: usize) -> Vec<u8> {
    let mut v = Vec::new();
    loop {
        let mut b = (n % 128) as u8;
        n /= 128;
        if n > 0 {
            b |= 0x80;
        }
        v.push(b);
        if n == 0 {
            return v;
        }
    }
}

fn packet(first: u8, body: &[u8]) -> Vec<u8> {
    let mut p = vec![first];
    p.extend(remaining_length(body.len()));
    p.extend_from_slice(body);
    p
}

/// Logs in. Ok((the logged-in connection, where)) or Err(what to fix, in plain words).
fn connect(
    host: &str,
    port: u16,
    user: &str,
    pass: &str,
    client_id: &str,
) -> Result<(TcpStream, String), String> {
    let host = host.trim();
    if host.is_empty() {
        return Err("Fill in your Home Assistant's address first.".into());
    }
    let addrs: Vec<_> = (host, port)
        .to_socket_addrs()
        .map_err(|_| format!("Can't find '{host}' on your network. Try its IP address (Settings > System > Network in Home Assistant)."))?
        .collect();
    let mut last = String::new();
    for addr in addrs
        .iter()
        .filter(|a| a.is_ipv4())
        .chain(addrs.iter().filter(|a| a.is_ipv6()))
    {
        let mut s = match TcpStream::connect_timeout(addr, Duration::from_secs(4)) {
            Ok(s) => s,
            Err(e) => {
                last = format!(
                    "Nothing answers on {addr} ({e}). Is the Mosquitto broker app running?"
                );
                continue;
            }
        };
        s.set_read_timeout(Some(Duration::from_secs(5))).ok();
        let mut body = Vec::new();
        put_str(&mut body, "MQTT");
        body.push(4);
        let mut flags = 0x02u8;
        if !user.is_empty() {
            flags |= 0x80;
        }
        if !pass.is_empty() {
            flags |= 0x40;
        }
        body.push(flags);
        body.extend_from_slice(&30u16.to_be_bytes());
        put_str(&mut body, client_id);
        if !user.is_empty() {
            put_str(&mut body, user);
        }
        if !pass.is_empty() {
            put_str(&mut body, pass);
        }
        s.write_all(&packet(0x10, &body))
            .map_err(|e| format!("Couldn't send to the broker: {e}"))?;
        let mut ack = [0u8; 4];
        s.read_exact(&mut ack)
            .map_err(|_| "The broker didn't answer the login.".to_string())?;
        if ack[0] != 0x20 {
            return Err("That port answers, but it isn't an MQTT broker.".into());
        }
        return match ack[3] {
            0 => Ok((s, addr.to_string())),
            4 | 5 => Err("The broker says the user name or password is wrong.".into()),
            c => Err(format!("The broker refused the login (code {c}).")),
        };
    }
    Err(if last.is_empty() {
        format!("'{host}' has no usable address.")
    } else {
        last
    })
}

fn disconnect(mut s: TcpStream) {
    let _ = s.write_all(&[0xE0, 0x00]);
    let _ = s.flush();
}

pub fn test(host: &str, port: u16, user: &str, pass: &str) -> Result<String, String> {
    let (s, addr) = connect(host, port, user, pass, "viceha-setup-test")?;
    disconnect(s);
    Ok(format!("Connected to the MQTT broker at {addr}."))
}

fn publish(s: &mut TcpStream, topic: &str, payload: &str, retain: bool) -> Result<(), String> {
    let mut body = Vec::new();
    put_str(&mut body, topic);
    body.extend_from_slice(payload.as_bytes());
    s.write_all(&packet(0x30 | retain as u8, &body))
        .map_err(|e| format!("Couldn't send to the broker: {e}"))
}

/// Reads one packet: (first byte, body). None when nothing came in time.
fn read_packet(s: &mut TcpStream) -> Option<(u8, Vec<u8>)> {
    let mut first = [0u8; 1];
    s.read_exact(&mut first).ok()?;
    let (mut len, mut mult) = (0usize, 1usize);
    for _ in 0..4 {
        let mut b = [0u8; 1];
        s.read_exact(&mut b).ok()?;
        len += (b[0] & 0x7F) as usize * mult;
        mult *= 128;
        if b[0] & 0x80 == 0 {
            break;
        }
    }
    let mut body = vec![0u8; len];
    s.read_exact(&mut body).ok()?;
    Some((first[0], body))
}

/// The retained message on `topic`, if there is one (waits up to 1.5 s for it).
fn read_retained(s: &mut TcpStream, topic: &str) -> Option<String> {
    let mut body = vec![0x00, 0x01];
    put_str(&mut body, topic);
    body.push(0);
    s.write_all(&packet(0x82, &body)).ok()?;
    s.set_read_timeout(Some(Duration::from_millis(300))).ok();
    let until = Instant::now() + Duration::from_millis(1500);
    while Instant::now() < until {
        let Some((first, b)) = read_packet(s) else {
            continue;
        };
        if first & 0xF0 == 0x30 && b.len() >= 2 {
            let tl = u16::from_be_bytes([b[0], b[1]]) as usize;
            let skip = 2 + tl + if first & 0x06 != 0 { 2 } else { 0 };
            if b.len() >= skip && b.get(2..2 + tl) == Some(topic.as_bytes()) {
                return Some(String::from_utf8_lossy(&b[skip..]).into_owned());
            }
        }
    }
    None
}

/// The plugin's entities, as in `kEntities` in src/viceha.cpp: (component, key, name, icon, extra fields, experimental).
pub const ENTITIES: &[(&str, &str, &str, &str, &str, bool)] = &[
    (
        "binary_sensor",
        "in_game",
        "In game",
        "mdi:gamepad-variant",
        "",
        false,
    ),
    (
        "sensor",
        "wanted_level",
        "Wanted level",
        "mdi:star",
        r#","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "wanted",
        "Wanted",
        "mdi:police-badge",
        "",
        false,
    ),
    (
        "sensor",
        "health",
        "Health",
        "mdi:heart",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    ("binary_sensor", "dead", "Wasted", "mdi:skull", "", false),
    (
        "binary_sensor",
        "in_vehicle",
        "In vehicle",
        "mdi:car",
        "",
        false,
    ),
    (
        "sensor",
        "speed",
        "Speed",
        "mdi:speedometer",
        r#","unit_of_measurement":"km/h","device_class":"speed","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "in_water",
        "In water",
        "mdi:waves",
        "",
        false,
    ),
    (
        "sensor",
        "game_time",
        "Game time",
        "mdi:clock-outline",
        "",
        false,
    ),
    (
        "sensor",
        "game_hour",
        "Game hour",
        "mdi:weather-sunset",
        r#","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "weather",
        "Weather",
        "mdi:weather-partly-cloudy",
        "",
        false,
    ),
    (
        "sensor",
        "weather_kind",
        "Weather type",
        "mdi:weather-cloudy-clock",
        r#","device_class":"enum","options":["clear","cloudy","fog","rain","storm","unknown"]"#,
        false,
    ),
    (
        "sensor",
        "rain",
        "Rain",
        "mdi:weather-rainy",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "test_mode",
        "Test mode",
        "mdi:test-tube",
        r#","entity_category":"diagnostic""#,
        false,
    ),
    (
        "binary_sensor",
        "on_bike",
        "On a bike",
        "mdi:motorbike",
        "",
        true,
    ),
    (
        "binary_sensor",
        "siren",
        "Siren on",
        "mdi:car-emergency",
        "",
        true,
    ),
    (
        "binary_sensor",
        "fighting",
        "In a fight",
        "mdi:sword-cross",
        "",
        false,
    ),
    (
        "binary_sensor",
        "explosion_near",
        "Explosion nearby",
        "mdi:bomb",
        "",
        false,
    ),
    (
        "sensor",
        "enemies",
        "Enemies fighting you",
        "mdi:account-group",
        r#","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "fires_near",
        "Fires nearby",
        "mdi:fire",
        r#","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "busted",
        "Busted",
        "mdi:handcuffs",
        "",
        true,
    ),
    (
        "binary_sensor",
        "on_fire",
        "On fire",
        "mdi:fire-alert",
        "",
        false,
    ),
    (
        "binary_sensor",
        "knocked_down",
        "Knocked down",
        "mdi:human-handsdown",
        "",
        false,
    ),
    (
        "binary_sensor",
        "reloading",
        "Reloading",
        "mdi:reload",
        "",
        false,
    ),
    (
        "sensor",
        "engine_health",
        "Engine health",
        "mdi:engine",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "body_health",
        "Body health",
        "mdi:car-wrench",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "airborne",
        "Vehicle in the air",
        "mdi:car-lifted-pickup",
        "",
        false,
    ),
    ("binary_sensor", "burnout", "Burnout", "mdi:tire", "", false),
    (
        "binary_sensor",
        "upside_down",
        "Upside down",
        "mdi:rotate-3d-variant",
        "",
        false,
    ),
    (
        "binary_sensor",
        "at_red_light",
        "At a red light",
        "mdi:traffic-light",
        "",
        true,
    ),
    (
        "binary_sensor",
        "car_alarm",
        "Car alarm",
        "mdi:car-key",
        "",
        true,
    ),
    (
        "sensor",
        "vehicle_type",
        "Vehicle type",
        "mdi:car-info",
        r#","device_class":"enum","options":["none","car","bike","boat","train"]"#,
        false,
    ),
    (
        "binary_sensor",
        "sprinting",
        "Sprinting",
        "mdi:run-fast",
        "",
        false,
    ),
    (
        "binary_sensor",
        "jumping",
        "Jumping",
        "mdi:human-handsup",
        "",
        false,
    ),
    (
        "binary_sensor",
        "climbing",
        "Climbing",
        "mdi:stairs-up",
        "",
        false,
    ),
    (
        "binary_sensor",
        "falling",
        "Falling",
        "mdi:arrow-down-bold",
        "",
        false,
    ),
    (
        "binary_sensor",
        "crouching",
        "Crouching",
        "mdi:human-male-height-variant",
        "",
        true,
    ),
    (
        "binary_sensor",
        "swimming",
        "Swimming",
        "mdi:swim",
        "",
        false,
    ),
    (
        "binary_sensor",
        "underwater",
        "Underwater",
        "mdi:diving-scuba",
        "",
        false,
    ),
    (
        "binary_sensor",
        "parachuting",
        "Parachuting",
        "mdi:parachute",
        "",
        false,
    ),
    (
        "sensor",
        "height",
        "Height above ground",
        "mdi:arrow-expand-vertical",
        r#","unit_of_measurement":"m","device_class":"distance","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "special_ability",
        "Special ability",
        "mdi:lightning-bolt",
        "",
        false,
    ),
    ("binary_sensor", "indoors", "Indoors", "mdi:home", "", false),
    (
        "sensor",
        "wind",
        "Wind",
        "mdi:weather-windy",
        r#","unit_of_measurement":"km/h","device_class":"wind_speed","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "snow",
        "Snow",
        "mdi:snowflake",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "game_weekday",
        "Game weekday",
        "mdi:calendar-week",
        r#","device_class":"enum","options":["monday","tuesday","wednesday","thursday","friday","saturday","sunday","unknown"]"#,
        false,
    ),
    (
        "sensor",
        "game_day",
        "Game day of the month",
        "mdi:calendar",
        "",
        false,
    ),
    (
        "sensor",
        "game_month",
        "Game month",
        "mdi:calendar-month",
        "",
        false,
    ),
    (
        "binary_sensor",
        "cinematic_cam",
        "Cinematic camera",
        "mdi:movie-open",
        "",
        false,
    ),
    (
        "binary_sensor",
        "screen_black",
        "Screen black or switching",
        "mdi:television-off",
        "",
        false,
    ),
    (
        "sensor",
        "rpm",
        "Engine RPM",
        "mdi:gauge",
        r#","unit_of_measurement":"rpm","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "revs",
        "Revs",
        "mdi:gauge-full",
        r#","unit_of_measurement":"%","state_class":"measurement""#,
        false,
    ),
    ("sensor", "gear", "Gear", "mdi:car-shift-pattern", "", false),
    (
        "sensor",
        "cash",
        "Cash",
        "mdi:cash",
        r#","unit_of_measurement":"$","state_class":"measurement""#,
        false,
    ),
    (
        "sensor",
        "bank",
        "Bank",
        "mdi:bank",
        r#","unit_of_measurement":"$","state_class":"measurement""#,
        false,
    ),
    (
        "binary_sensor",
        "phone_open",
        "Phone open",
        "mdi:cellphone",
        "",
        false,
    ),
    (
        "binary_sensor",
        "phone_notification",
        "Phone notification",
        "mdi:message-badge",
        "",
        false,
    ),
    (
        "binary_sensor",
        "saving",
        "Saving",
        "mdi:content-save",
        "",
        false,
    ),
    (
        "sensor",
        "objective",
        "Objective",
        "mdi:flag-checkered",
        "",
        false,
    ),
    (
        "binary_sensor",
        "paused",
        "Paused",
        "mdi:pause-circle",
        "",
        false,
    ),
    (
        "switch",
        "light_effects",
        "Light effects",
        "mdi:lightbulb-auto",
        "",
        false,
    ),
];

fn json_str(s: &str) -> String {
    serde_json::to_string(s).unwrap_or_else(|_| "\"\"".into())
}

/// The discovery messages: (topic, payload). The same as the plugin's publishDiscovery().
pub fn discovery(st: &Settings, version: &str) -> Vec<(String, String)> {
    let topic = st.topic.trim();
    let dev = format!(
        r#"{{"identifiers":[{}],"name":{},"manufacturer":"ViceHA","model":"GTA VI game state","sw_version":{}}}"#,
        json_str(topic),
        json_str(&st.device_name),
        json_str(version)
    );
    ENTITIES
        .iter()
        .map(|&(component, key, name, icon, extra, experimental)| {
            let t = format!("{}/{component}/{topic}/{key}/config", st.discovery_prefix.trim());
            if experimental && !st.experimental {
                return (t, String::new()); // an empty retained config removes the entity
            }
            let j = format!(
                r#"{{"name":"{name}","unique_id":{},"default_entity_id":{},"state_topic":{},"value_template":"{{{{ value_json.{key} }}}}","availability_topic":{},"icon":"{icon}"{extra}{command},"device":{dev}}}"#,
                json_str(&format!("{topic}_{key}")),
                json_str(&format!("{component}.{topic}_{key}")),
                json_str(&format!("{topic}/state")),
                json_str(&format!("{topic}/status")),
                // A switch: Home Assistant sends ON/OFF here (the plugin listens while the game runs).
                command = if component == "switch" { format!(r#","command_topic":{}"#, json_str(&format!("{topic}/{key}/set"))) } else { String::new() },
            );
            (t, j)
        })
        .collect()
}

/// Publishes the GTA VI device to Home Assistant now, without the game.
pub fn add_device(st: &Settings, version: &str) -> Result<String, String> {
    if st.topic.trim().is_empty() || st.discovery_prefix.trim().is_empty() {
        return Err("Topic and discovery prefix can't be empty (More settings).".into());
    }
    let (mut s, _) = connect(
        &st.host,
        st.port,
        &st.username,
        &st.password,
        "viceha-setup",
    )?;
    for (t, j) in discovery(st, version) {
        publish(&mut s, &t, &j, true)?;
    }
    // Without a status the entities would show "unknown"; "offline" shows them as unavailable until the game runs.
    // A status that is there already is left alone: the game may be running right now.
    let status = format!("{}/status", st.topic.trim());
    if read_retained(&mut s, &status).is_none() {
        publish(&mut s, &status, "offline", true)?;
    }
    disconnect(s);
    Ok("The GTA VI device is in Home Assistant now (Settings > Devices & services > MQTT). Its entities show as \
        unavailable until the game runs, but you can already pick them in the effects."
        .into())
}

#[cfg(test)]
mod tests {
    use std::io::{Read, Write};

    fn broker(code: u8) -> u16 {
        let l = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = l.local_addr().unwrap().port();
        std::thread::spawn(move || {
            let (mut c, _) = l.accept().unwrap();
            let mut buf = [0u8; 256];
            let n = c.read(&mut buf).unwrap();
            assert_eq!(buf[0], 0x10);
            assert!(
                buf[..n].windows(4).any(|w| w == b"user")
                    && buf[..n].windows(4).any(|w| w == b"pass")
            );
            c.write_all(&[0x20, 2, 0, code]).unwrap();
        });
        port
    }

    #[test]
    fn login_ok_and_wrong_password() {
        assert!(super::test("127.0.0.1", broker(0), "user", "pass").is_ok());
        assert!(
            super::test("127.0.0.1", broker(5), "user", "pass")
                .unwrap_err()
                .contains("password")
        );
        assert!(super::test("", 1883, "", "").is_err());
    }

    #[test]
    fn same_entities_as_the_plugin() {
        // The plugin's list is the original: every key and name here must be in src/viceha.cpp's kEntities.
        let cpp =
            std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../src/viceha.cpp"))
                .unwrap();
        let start = cpp.find("kEntities[]").unwrap();
        let table = &cpp[start..start + cpp[start..].find("};").unwrap()];
        assert_eq!(
            table.matches("{\"").count(),
            super::ENTITIES.len(),
            "same number of entities"
        );
        for (component, key, name, icon, _, _) in super::ENTITIES {
            let row = format!("{{\"{component}\", \"{key}\", \"{name}\", \"{icon}\"");
            assert!(table.contains(&row), "missing in the plugin: {row}");
        }
    }

    #[test]
    fn discovery_is_valid_json() {
        let st = crate::install::Settings {
            device_name: "My \"GTA\" PC".into(),
            ..Default::default()
        };
        let d = super::discovery(&st, "1.2.3");
        assert_eq!(d.len(), super::ENTITIES.len());
        for (t, j) in &d {
            assert!(t.starts_with("homeassistant/") && t.ends_with("/config"));
            if j.is_empty() {
                continue;
            }
            let v: serde_json::Value = serde_json::from_str(j).expect(j);
            assert_eq!(v["device"]["name"], "My \"GTA\" PC");
            assert_eq!(v["device"]["sw_version"], "1.2.3");
            assert!(
                v["value_template"]
                    .as_str()
                    .unwrap()
                    .starts_with("{{ value_json.")
            );
        }
        assert!(
            d.iter().any(|(t, j)| t.contains("/siren/") && j.is_empty()),
            "experimental off: removed"
        );
    }

    #[test]
    fn add_device_publishes_everything() {
        let l = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = l.local_addr().unwrap().port();
        let h = std::thread::spawn(move || {
            let (mut c, _) = l.accept().unwrap();
            c.set_read_timeout(Some(std::time::Duration::from_secs(5)))
                .unwrap();
            let (first, _) = super::read_packet(&mut c).unwrap();
            assert_eq!(first, 0x10);
            c.write_all(&[0x20, 2, 0, 0]).unwrap();
            let mut got = Vec::new();
            while let Some((first, body)) = super::read_packet(&mut c) {
                match first & 0xF0 {
                    0x30 => {
                        let tl = u16::from_be_bytes([body[0], body[1]]) as usize;
                        got.push((
                            first & 1 == 1,
                            String::from_utf8_lossy(&body[2..2 + tl]).to_string(),
                        ));
                    }
                    0x80 => c.write_all(&[0x90, 3, 0, 1, 0]).unwrap(), // SUBACK, and no retained status
                    0xE0 => break,
                    _ => {}
                }
            }
            got
        });
        let st = crate::install::Settings {
            host: "127.0.0.1".into(),
            port,
            ..Default::default()
        };
        super::add_device(&st, "9.9.9").unwrap();
        let got = h.join().unwrap();
        assert_eq!(got.len(), super::ENTITIES.len() + 1);
        assert!(got.iter().all(|(retained, _)| *retained));
        assert_eq!(got.last().unwrap().1, "viceha/status");
    }
}
