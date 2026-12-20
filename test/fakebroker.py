# Test MQTT broker on 127.0.0.1:18830: answers CONNECT and SUBSCRIBE, prints and checks every PUBLISH.
import socket, json, sys, time
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("127.0.0.1", 18830)); s.listen(1)
s.settimeout(30)
c, _ = s.accept(); t0 = time.time(); c.settimeout(60)  # more than a keep-alive: a missing ping shows as a drop, not a timeout
buf = b""; bad = 0; n = 0; pings = 0
def rd():
    global buf
    while True:
        if len(buf) >= 2:
            l = 0; m = 1; i = 1
            while i < len(buf):
                b = buf[i]; l += (b & 127) * m; m *= 128; i += 1
                if not b & 128: break
            if len(buf) >= i + l:
                p = (buf[0], buf[i:i+l]); buf = buf[i+l:]; return p
        d = c.recv(65536)
        if not d: return None
        buf += d
while True:
    try: p = rd()
    except socket.timeout: break
    if p is None: print("closed by ViceHA after %d s" % (time.time() - t0)); break
    t, body = p
    k = t >> 4
    if k == 1:
        fl = body[7]; print("CONNECT flags=%#x keepalive=%d" % (fl, body[8] << 8 | body[9])); c.send(b"\x20\x02\x00\x00")
    elif k == 8:
        print("SUBSCRIBE", body[4:4+(body[2]<<8|body[3])].decode()); c.send(b"\x90\x03" + body[:2] + b"\x00")
        c.send(b"\x30" + bytes([2+len("homeassistant/status")+6]) + b"\x00\x14homeassistant/status" + b"online")
    elif k == 3:
        tl = body[0] << 8 | body[1]; topic = body[2:2+tl].decode(); pl = body[2+tl:].decode(); n += 1
        ok = True
        if pl and pl not in ("online", "offline"):
            try: json.loads(pl)
            except Exception as e: ok = False; bad += 1; print("BAD JSON", topic, e)
        # As Home Assistant's switch would: once the game is back from the pause menu with the effects off, turn them on.
        global sent_on
        if "/state" in topic and '"light_effects":"OFF","paused":"OFF"' in pl and not globals().get("sent_on"):
            sent_on = True; tp = b"viceha/light_effects/set"
            c.send(b"\x30" + bytes([2 + len(tp) + 2]) + bytes([0, len(tp)]) + tp + b"ON"); print("SENT viceha/light_effects/set ON")
        if "/config" in topic and "light_effects" in topic: print("PUBLISH retain=%d %s %s" % (t & 1, topic, pl[:400])); continue
        if "/config" in topic and n > 3 and "wanted_level" not in topic: continue
        if n > 60 and "/state" in topic and "light_effects\":\"OFF" not in pl and "paused\":\"ON" not in pl: continue  # long runs: don't print every update
        print("PUBLISH retain=%d %s %s" % (t & 1, topic, pl[:400]))
    elif k == 12: pings += 1; print("PINGREQ at %d s (publishes so far: %d)" % (time.time() - t0, n)); c.send(b"\xd0\x00")
    elif k == 14: print("DISCONNECT"); break
print("publishes:", n, "bad json:", bad, "pings:", pings, "connected for %d s" % (time.time() - t0))
