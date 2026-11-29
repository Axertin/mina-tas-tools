//! Drives the adapter binary over stdio against a scripted stand-in for the mod.

use serde_json::{Value, json};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{self, Receiver};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

const QUIET: Duration = Duration::from_millis(300);

/// The adapter, as an editor sees it.
struct Dap {
    child: Child,
    stdin: ChildStdin,
    rx: Receiver<Value>,
    seq: i64,
    /// Messages read while waiting for another.
    events: Vec<Value>,
}

impl Dap {
    /// Starts the adapter and sends it `initialize`.
    fn start() -> Dap {
        let mut child = Command::new(env!("CARGO_BIN_EXE_mina-tas-dap"))
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let stdin = child.stdin.take().unwrap();
        let mut out = BufReader::new(child.stdout.take().unwrap());
        let (tx, rx) = mpsc::channel();
        std::thread::spawn(move || {
            loop {
                let mut header = String::new();
                if out.read_line(&mut header).unwrap_or(0) == 0 {
                    return;
                }
                let len = header.trim().strip_prefix("Content-Length:").unwrap();
                let mut body = vec![0; len.trim().parse().unwrap()];
                out.read_line(&mut String::new()).unwrap();
                out.read_exact(&mut body).unwrap();
                if tx.send(serde_json::from_slice(&body).unwrap()).is_err() {
                    return;
                }
            }
        });
        let mut dap = Dap {
            child,
            stdin,
            rx,
            seq: 0,
            events: Vec::new(),
        };
        let init = dap.request("initialize", json!({"adapterID": "mina-tas"}));
        assert_eq!(init["body"]["supportsStepBack"], true);
        assert_eq!(init["body"]["supportsGotoTargetsRequest"], true);
        dap
    }

    fn next(&self) -> Value {
        self.rx
            .recv_timeout(Duration::from_secs(10))
            .expect("the adapter went quiet")
    }

    /// Writes raw bytes to the adapter.
    fn raw(&mut self, bytes: &[u8]) {
        self.stdin.write_all(bytes).unwrap();
        self.stdin.flush().unwrap();
    }

    /// Sends a request and returns its response. Panics unless it succeeded.
    fn request(&mut self, command: &str, arguments: Value) -> Value {
        let msg = self.request_any(command, arguments);
        assert_eq!(msg["success"], true, "{command} failed: {msg}");
        msg
    }

    /// Sends a request and returns its response, keeping events seen meanwhile.
    fn request_any(&mut self, command: &str, arguments: Value) -> Value {
        self.seq += 1;
        let body =
            json!({"seq": self.seq, "type": "request", "command": command, "arguments": arguments})
                .to_string();
        self.raw(format!("Content-Length: {}\r\n\r\n{body}", body.len()).as_bytes());
        loop {
            let msg = self.next();
            if msg["type"] == "response" && msg["request_seq"] == self.seq {
                return msg;
            }
            self.events.push(msg);
        }
    }

    /// The body of the first event of that name. Waits for it.
    fn event(&mut self, name: &str) -> Value {
        loop {
            if let Some(i) = self.events.iter().position(|e| e["event"] == name) {
                return self.events.remove(i)["body"].take();
            }
            let msg = self.next();
            self.events.push(msg);
        }
    }

    /// True when no event of that name is waiting or arrives within `QUIET`.
    fn no_event(&mut self, name: &str) -> bool {
        while let Ok(msg) = self.rx.recv_timeout(QUIET) {
            self.events.push(msg);
        }
        !self.events.iter().any(|e| e["event"] == name)
    }

    /// The text of the next console line, and the event body it came in.
    fn output(&mut self) -> (String, Value) {
        let body = self.event("output");
        (body["output"].as_str().unwrap().to_string(), body)
    }

    /// Sends `disconnect` and waits for the adapter to exit cleanly.
    fn disconnect(mut self) {
        self.request("disconnect", json!({}));
        assert!(self.child.wait().unwrap().success());
    }

    /// Closes the adapter's stdin and waits for it to exit cleanly.
    fn close(mut self) {
        drop(self.stdin);
        assert!(self.child.wait().unwrap().success());
    }
}

fn hello(protocol: u32) -> Vec<u8> {
    let hello = json!({"event": "hello", "protocol": protocol, "revision": 149150, "movie": ""});
    format!("{hello}\n").into_bytes()
}

/// A stand-in mod that takes one connection. It sends `greeting`, then hands the id
/// and text of each command to `answer` and sends back the lines that returns. An
/// answer of None closes the socket.
fn stand_in(
    greeting: Vec<u8>,
    mut answer: impl FnMut(&str, &str) -> Option<Vec<Value>> + Send + 'static,
) -> (u16, JoinHandle<()>) {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    let thread = std::thread::spawn(move || {
        let (sock, _) = listener.accept().unwrap();
        let mut out = sock.try_clone().unwrap();
        out.write_all(&greeting).unwrap();
        for line in BufReader::new(sock).lines() {
            let Ok(line) = line else { return };
            let (id, cmd) = line.split_once(' ').unwrap();
            let id = id.strip_prefix('@').expect("every command carries an id");
            match answer(id, cmd) {
                Some(lines) => lines.iter().for_each(|v| writeln!(out, "{v}").unwrap()),
                None => return,
            }
        }
    });
    (port, thread)
}

/// Answers nothing, and keeps the socket open until the adapter lets go of it.
fn silent(_id: &str, _cmd: &str) -> Option<Vec<Value>> {
    Some(vec![])
}

fn held(tick: u32) -> Value {
    json!({"state": "held", "reason": "stop", "file": "/m.tas", "line": 9, "tick": tick, "movie_tick": tick,
           "room": 0, "room_clock": 1.0, "x": 0.0, "y": 0.0, "hash": "0000000000000001"})
}

/// Answers every command with the status of a game held on that tick.
fn held_game(tick: u32) -> impl FnMut(&str, &str) -> Option<Vec<Value>> {
    move |id, cmd| {
        let mut reply = held(tick);
        reply["ok"] = json!(cmd);
        reply["id"] = json!(id);
        Some(vec![reply])
    }
}

fn stop(dir: &Path, reason: &str, file: &str, line: u32, tick: u32) -> Value {
    json!({
        "state": "paused", "reason": reason, "file": dir.join(file), "line": line,
        "tick": tick, "movie_tick": tick - 100, "room": 0, "room_clock": 5.699968,
        "x": 189.2, "y": -255.5, "hash": "98B3F0D1C2A4E677",
    })
}

/// Answers commands as docs/protocol.md describes and logs each one. Lines 3 and 4 of
/// main.tas bind to the step on line 4. Nothing binds past line 5 until `rate` fakes a
/// reload that adds a step on line 7.
fn scripted_game(
    dir: PathBuf,
    log: Arc<Mutex<Vec<String>>>,
) -> impl FnMut(&str, &str) -> Option<Vec<Value>> {
    let movie = dir.join("main.tas");
    let mut here = stop(&dir, "pause", "main.tas", 1, 100);
    let mut last_line = 5;
    let mut next_id = 1;
    let mut breaks: Vec<(i64, u32)> = Vec::new();
    move |id, cmd| {
        log.lock().unwrap().push(cmd.to_string());
        let words: Vec<&str> = cmd.split(' ').collect();
        // The events that follow the reply.
        let mut then = Vec::new();
        let mut stops = |why: &str, file: &str, line: u32, tick: u32| {
            let mut ev = stop(&dir, why, file, line, tick);
            here = ev.clone();
            ev["event"] = json!("stopped");
            vec![json!({"event": "running", "state": "playing"}), ev]
        };
        let mut reply = match words[0] {
            "load" => json!({"ok": "load", "movie": movie, "state": "playing"}),
            "pause" => {
                let mut ev = here.clone();
                ev["event"] = json!("stopped");
                then = vec![ev];
                json!({"ok": "pause"})
            }
            "restart" => {
                then = stops("breakpoint", "main.tas", 4, 500);
                json!({"ok": "restart", "state": "seeking"})
            }
            "break" => {
                let (file, asked) = words[1].rsplit_once(':').unwrap();
                let asked: u32 = asked.parse().unwrap();
                assert_eq!(Path::new(file), movie, "break names the file in full");
                if asked > last_line {
                    json!({"error": format!("there is no step at or after {file}:{asked}")})
                } else {
                    breaks.push((next_id, asked));
                    next_id += 1;
                    let line = if asked == 3 { 4 } else { asked };
                    json!({"ok": "break", "breakpoint": next_id - 1, "bound": true, "file": movie, "line": line,
                           "asked_file": movie, "asked_line": asked, "count": breaks.len()})
                }
            }
            "unbreak" => {
                let gone: i64 = words[1].parse().expect("unbreak names an id");
                breaks.retain(|b| b.0 != gone);
                json!({"ok": "unbreak", "removed": 1, "count": breaks.len()})
            }
            "play" => {
                then = stops("breakpoint", "main.tas", 4, 500);
                json!({"ok": "play"})
            }
            "step" if words[1] == "1" => {
                then = stops("step", "main.tas", 5, 501);
                json!({"ok": "step"})
            }
            "step" => {
                then = stops("step", "main.tas", 4, 500);
                json!({"ok": "step"})
            }
            "seek" => {
                then = stops("seek", "parts/b.tas", 2, 650);
                json!({"ok": "seek"})
            }
            "status" => {
                let mut s = here.clone();
                s["ok"] = json!("status");
                s["movie"] = json!(movie);
                s["rate"] = json!(1.0);
                s["errors"] = json!(0);
                s
            }
            // Fakes unsolicited events: a broken edit, a good edit that moves a
            // breakpoint down a line, a wait ending and a hotkey.
            "rate" => {
                last_line = 7;
                let list: Vec<Value> = breaks
                    .iter()
                    .map(|&(id, asked)| json!({"breakpoint": id, "bound": true, "file": movie, "line": asked + 1, "asked_file": movie, "asked_line": asked}))
                    .collect();
                then = vec![
                    json!({"event": "error", "file": dir.join("parts/b.tas"), "line": 3, "message": "unknown button 'NOPE'"}),
                    json!({"event": "reloaded", "movie": movie, "restarted": false, "first_changed_step": 3, "state": "paused",
                           "message": "the change is ahead of the cursor, nothing restarted"}),
                    json!({"event": "breakpoints", "breakpoints": list}),
                    json!({"event": "waited", "file": movie, "line": 2, "ticks": 181, "command": "waitroom"}),
                    json!({"event": "running", "state": "seeking", "target": {"end": true}}),
                    json!({"event": "never heard of it"}),
                ];
                json!({"ok": "rate", "rate": 0.5})
            }
            _ => json!({"error": "unknown command"}),
        };
        reply["id"] = json!(id);
        then.insert(0, reply);
        Some(then)
    }
}

#[test]
fn a_debugging_session() {
    // The adapter passes paths on and never opens them.
    let dir = std::env::temp_dir().join("mina-tas-dap");
    let main = dir.join("main.tas");
    let b = dir.join("parts/b.tas");
    let log = Arc::new(Mutex::new(Vec::new()));
    let (port, game) = stand_in(hello(2), scripted_game(dir, log.clone()));

    let mut dap = Dap::start();
    dap.request("attach", json!({"movie": main, "port": port}));
    dap.event("initialized");

    // Lines 3 and 4 bind to one step but stay two breakpoints. Line 7 has no step.
    let r = dap.request(
        "setBreakpoints",
        json!({"source": {"path": main}, "breakpoints": [{"line": 3}, {"line": 4}, {"line": 5}, {"line": 7}]}),
    );
    let bps = r["body"]["breakpoints"].as_array().unwrap();
    assert_eq!(bps[0], json!({"id": 1, "verified": true, "line": 4}));
    assert_eq!(bps[1], json!({"id": 2, "verified": true, "line": 4}));
    assert_eq!(bps[2], json!({"id": 3, "verified": true, "line": 5}));
    assert_eq!(bps[3]["verified"], false);
    assert!(bps[3]["message"].as_str().unwrap().contains("no step"));
    // Dropping line 3 removes only that one, by id.
    let r = dap.request(
        "setBreakpoints",
        json!({"source": {"path": main}, "breakpoints": [{"line": 4}, {"line": 5}, {"line": 7}]}),
    );
    let bps = r["body"]["breakpoints"].as_array().unwrap();
    assert_eq!(bps[0], json!({"id": 2, "verified": true, "line": 4}));
    assert_eq!(bps[2]["id"], 4);
    // The attach loaded and paused the movie without reporting the pause. The run
    // starts here, and the first stop reported is on a breakpoint.
    assert!(dap.no_event("stopped"));
    dap.request("configurationDone", json!({}));
    dap.event("continued");
    assert_eq!(dap.event("stopped")["reason"], "breakpoint");
    assert!(dap.no_event("stopped"));

    dap.request("continue", json!({"threadId": 1}));
    dap.event("continued");
    assert_eq!(dap.event("stopped")["reason"], "breakpoint");

    let threads = dap.request("threads", json!({}));
    assert_eq!(threads["body"]["threads"][0]["id"], 1);
    let trace = dap.request("stackTrace", json!({"threadId": 1}));
    let frame = &trace["body"]["stackFrames"][0];
    assert_eq!(frame["name"], "tick 500 (movie tick 400)");
    assert_eq!(frame["source"]["path"], json!(main));
    assert_eq!(frame["line"], 4);
    let scopes = dap.request("scopes", json!({"frameId": 1}));
    let vars = dap.request(
        "variables",
        json!({"variablesReference": scopes["body"]["scopes"][0]["variablesReference"]}),
    );
    let vars = vars["body"]["variables"].as_array().unwrap();
    let value = |name: &str| &vars.iter().find(|v| v["name"] == name).unwrap()["value"];
    assert_eq!(vars[0]["name"], "tick");
    assert_eq!(value("tick"), "500");
    assert_eq!(value("position"), "(189.2, -255.5)");
    assert_eq!(value("hash"), "98B3F0D1C2A4E677");
    assert_eq!(value("rate"), "1.0");
    // Only the one scope has variables.
    let none = dap.request("variables", json!({"variablesReference": 7}));
    assert_eq!(none["body"]["variables"], json!([]));

    dap.request("next", json!({"threadId": 1}));
    assert_eq!(dap.event("stopped")["reason"], "step");
    dap.request("stepBack", json!({"threadId": 1}));
    assert_eq!(dap.event("stopped")["reason"], "step");

    let targets = dap.request("gotoTargets", json!({"source": {"path": b}, "line": 2}));
    let id = targets["body"]["targets"][0]["id"].clone();
    // A target never offered is refused and nothing is sent.
    let r = dap.request_any("goto", json!({"threadId": 1, "targetId": 99}));
    assert_eq!(r["success"], false);
    dap.request("goto", json!({"threadId": 1, "targetId": id}));
    assert_eq!(dap.event("stopped")["reason"], "goto");

    let r = dap.request(
        "evaluate",
        json!({"expression": "rate 0.5", "context": "repl"}),
    );
    assert_eq!(r["body"]["result"], r#"{"ok":"rate","rate":0.5}"#);
    // The reload moved both bound breakpoints down a line and gave line 7 a step.
    for want in [
        json!({"id": 2, "verified": true, "line": 5}),
        json!({"id": 3, "verified": true, "line": 6}),
        json!({"id": 4, "verified": true, "line": 7}),
    ] {
        let changed = json!({"reason": "changed", "breakpoint": want});
        assert_eq!(dap.event("breakpoint"), changed);
    }
    // An unsolicited run is still reported.
    dap.event("continued");
    let (said, out) = dap.output();
    assert!(said.contains("unknown button 'NOPE'"), "{said}");
    assert_eq!(out["source"]["path"], json!(b));
    assert_eq!(out["line"], 3);
    let (said, _) = dap.output();
    assert!(said.starts_with("reloaded: "), "{said}");
    let (said, out) = dap.output();
    assert_eq!(said, "waitroom took 181 ticks\n");
    assert_eq!(out["source"]["path"], json!(main));
    assert_eq!(out["line"], 2);

    dap.disconnect();
    game.join().unwrap();

    let sent = log.lock().unwrap().clone();
    let m = main.display();
    assert_eq!(
        sent,
        [
            format!("load {m}"),
            "pause".into(),
            format!("break {m}:3"),
            format!("break {m}:4"),
            format!("break {m}:5"),
            format!("break {m}:7"),
            "unbreak 1".into(),
            "restart".into(),
            "play".into(),
            "status".into(),
            "step 1".into(),
            "step -1".into(),
            format!("seek {}:2", b.display()),
            "rate 0.5".into(),
            format!("break {m}:7"),
            "unbreak 2".into(),
            "unbreak 3".into(),
            "unbreak 4".into(),
        ]
    );
}

#[test]
fn a_mod_of_another_protocol_version_is_refused() {
    let (port, game) = stand_in(hello(1), silent);
    let mut dap = Dap::start();
    let r = dap.request_any("attach", json!({"port": port}));
    assert_eq!(r["success"], false);
    let why = r["message"].as_str().unwrap();
    assert!(
        why.contains("protocol 1") && why.contains("speaks 2"),
        "{why}"
    );
    dap.close();
    game.join().unwrap();
}

#[test]
fn a_stop_before_configuration_is_reported_once() {
    // The stop arrives right after the hello, and again in the status reply.
    let mut stopped = held(700);
    stopped["event"] = json!("stopped");
    let greeting = [hello(2), format!("{stopped}\n").into_bytes()].concat();
    let (port, game) = stand_in(greeting, held_game(700));
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": port}));
    dap.event("initialized");
    assert!(dap.no_event("stopped"));
    dap.request("configurationDone", json!({}));
    let stopped = dap.event("stopped");
    let description = stopped["description"].as_str().unwrap();
    assert!(description.starts_with("held"), "{description}");
    assert!(dap.no_event("stopped"));
    dap.close();
    game.join().unwrap();
}

#[test]
fn a_game_that_exits_fails_the_request_at_once_and_says_so() {
    let (port, game) = stand_in(hello(2), |_, _| None);
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": port}));
    dap.event("initialized");
    let began = Instant::now();
    let r = dap.request_any("pause", json!({"threadId": 1}));
    assert_eq!(r["success"], false);
    let why = r["message"].as_str().unwrap();
    assert!(why.contains("exited or crashed"), "{why}");
    assert!(began.elapsed() < Duration::from_secs(5));
    // The reason is on the console before the response, and terminated comes after.
    let said: Vec<&Value> = dap.events.iter().collect();
    assert_eq!(said.len(), 1, "{said:?}");
    assert_eq!(said[0]["body"]["category"], "stderr");
    let line = said[0]["body"]["output"].as_str().unwrap();
    assert!(line.contains("exited or crashed"), "{line}");
    dap.event("terminated");
    // Later requests fail at once.
    let r = dap.request_any("pause", json!({"threadId": 1}));
    assert!(r["message"].as_str().unwrap().contains("not connected"));
    dap.disconnect();
    game.join().unwrap();
}

#[test]
fn an_attach_that_fails_says_so_on_the_console_too() {
    // A port nothing listens on.
    let port = TcpListener::bind("127.0.0.1:0")
        .unwrap()
        .local_addr()
        .unwrap()
        .port();
    let mut dap = Dap::start();
    let r = dap.request_any("attach", json!({"port": port}));
    assert_eq!(r["success"], false);
    let why = r["message"].as_str().unwrap();
    assert!(why.contains("cannot reach the game"), "{why}");
    let (line, body) = dap.output();
    assert_eq!(body["category"], "stderr");
    assert!(line.contains("cannot reach the game"), "{line}");
    assert!(dap.no_event("terminated"));
    dap.disconnect();
}

#[test]
fn a_session_idle_for_longer_than_the_hello_wait_stays_up() {
    let (port, game) = stand_in(hello(2), held_game(700));
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": port}));
    dap.event("initialized");
    dap.request("configurationDone", json!({}));
    dap.event("stopped");
    // Nothing crosses the socket for longer than the five seconds the hello gets.
    std::thread::sleep(Duration::from_secs(7));
    assert!(dap.no_event("terminated"));
    assert!(dap.events.iter().all(|e| e["event"] != "output"));
    let frames = dap.request("stackTrace", json!({"threadId": 1}));
    assert_eq!(
        frames["body"]["stackFrames"][0]["name"],
        "tick 700 (movie tick 700)"
    );
    dap.close();
    game.join().unwrap();
}

#[test]
fn a_game_that_hangs_costs_one_timeout_and_says_so() {
    let (port, game) = stand_in(hello(2), silent);
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": port, "replyTimeout": 0.5}));
    let began = Instant::now();
    let r = dap.request_any("pause", json!({"threadId": 1}));
    assert_eq!(r["success"], false);
    let why = r["message"].as_str().unwrap();
    assert!(why.contains("hung or stalled"), "{why}");
    dap.event("terminated");
    // Disconnect does not wait a timeout per breakpoint.
    dap.disconnect();
    assert!(began.elapsed() < Duration::from_secs(5));
    game.join().unwrap();
}

#[test]
fn a_second_attach_replaces_the_first() {
    let (old_port, old_game) = stand_in(hello(2), silent);
    let (port, game) = stand_in(hello(2), held_game(1));
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": old_port}));
    dap.request("attach", json!({"port": port}));
    // The first socket is closed.
    old_game.join().unwrap();
    // That close does not end the second session.
    assert!(dap.no_event("terminated"));
    let trace = dap.request("stackTrace", json!({"threadId": 1}));
    assert_eq!(
        trace["body"]["stackFrames"][0]["name"],
        "tick 1 (movie tick 1)"
    );
    dap.close();
    game.join().unwrap();
}

#[test]
fn a_malformed_frame_does_not_end_the_session() {
    let mut dap = Dap::start();
    // A body that is not JSON, then a header block with no length and a stray body.
    dap.raw(b"Content-Length: 5\r\n\r\nnope!");
    dap.raw(b"Content-Type: text/plain\r\n\r\n{\"seq\":1}");
    let r = dap.request("threads", json!({}));
    assert_eq!(r["body"]["threads"][0]["id"], 1);
    let said = dap.events.iter().filter(|e| e["event"] == "output");
    assert_eq!(said.count(), 2, "{:?}", dap.events);
    dap.close();
}

#[test]
fn a_line_from_the_mod_that_is_not_utf8_is_skipped() {
    let after = json!({"event": "error", "file": "/m.tas", "line": 2, "message": "y"});
    let greeting = [
        hello(2),
        b"{\"event\":\"error\",\"file\":\"caf\xE9.tas\",\"line\":1,\"message\":\"x\"}\n".to_vec(),
        b"\xFF\xFE\n".to_vec(),
        format!("{after}\n").into_bytes(),
    ]
    .concat();
    let (port, game) = stand_in(greeting, silent);
    let mut dap = Dap::start();
    dap.request("attach", json!({"port": port}));
    // The lines either side of the bad one arrive and the session stays up.
    let (said, _) = dap.output();
    assert!(said.contains(".tas:1: x"), "{said}");
    let (said, _) = dap.output();
    assert_eq!(said, "/m.tas:2: y\n");
    assert!(dap.no_event("terminated"));
    dap.close();
    game.join().unwrap();
}
