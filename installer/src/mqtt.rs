//! "Test connection": logs in to the MQTT broker once, the way the plugin will, and logs out.

use std::io::{Read, Write};
use std::net::{TcpStream, ToSocketAddrs};
use std::time::Duration;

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

/// Ok(what worked) or Err(what to fix), in plain words.
pub fn test(host: &str, port: u16, user: &str, pass: &str) -> Result<String, String> {
    let host = host.trim();
    if host.is_empty() {
        return Err("Fill in your Home Assistant's address first.".into());
    }
    let addrs: Vec<_> = (host, port)
        .to_socket_addrs()
        .map_err(|_| format!("Can't find '{host}' on your network. Try its IP address (Settings > System > Network in Home Assistant)."))?
        .collect();
    let mut last = String::new();
    for addr in addrs.iter().filter(|a| a.is_ipv4()).chain(addrs.iter().filter(|a| a.is_ipv6())) {
        let mut s = match TcpStream::connect_timeout(addr, Duration::from_secs(4)) {
            Ok(s) => s,
            Err(e) => {
                last = format!("Nothing answers on {addr} ({e}). Is the Mosquitto broker app running?");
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
        body.extend_from_slice(&10u16.to_be_bytes());
        put_str(&mut body, "viceha-setup-test");
        if !user.is_empty() {
            put_str(&mut body, user);
        }
        if !pass.is_empty() {
            put_str(&mut body, pass);
        }
        let mut pkt = vec![0x10];
        pkt.extend(remaining_length(body.len()));
        pkt.extend(body);
        s.write_all(&pkt).map_err(|e| format!("Couldn't send to the broker: {e}"))?;
        let mut ack = [0u8; 4];
        s.read_exact(&mut ack).map_err(|_| "The broker didn't answer the login.".to_string())?;
        let _ = s.write_all(&[0xE0, 0x00]);
        if ack[0] != 0x20 {
            return Err("That port answers, but it isn't an MQTT broker.".into());
        }
        return match ack[3] {
            0 => Ok(format!("Connected to the MQTT broker at {addr}.")),
            4 | 5 => Err("The broker says the user name or password is wrong.".into()),
            c => Err(format!("The broker refused the login (code {c}).")),
        };
    }
    Err(if last.is_empty() { format!("'{host}' has no usable address.") } else { last })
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
            assert!(buf[..n].windows(4).any(|w| w == b"user") && buf[..n].windows(4).any(|w| w == b"pass"));
            c.write_all(&[0x20, 2, 0, code]).unwrap();
        });
        port
    }

    #[test]
    fn login_ok_and_wrong_password() {
        assert!(super::test("127.0.0.1", broker(0), "user", "pass").is_ok());
        assert!(super::test("127.0.0.1", broker(5), "user", "pass").unwrap_err().contains("password"));
        assert!(super::test("", 1883, "", "").is_err());
    }
}
