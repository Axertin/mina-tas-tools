//! Debug Adapter Protocol server for the mina-tas mod.
//!
//! Speaks DAP on stdin and stdout and turns each request into a command on the
//! mod's socket (docs/protocol.md). One thread reads DAP frames, one reads socket
//! lines, and the main thread handles both in arrival order. Command replies have
//! their own channel, so a request can wait for its reply while events queue.
//!
//! An attach that names a movie loads and pauses it. configurationDone sends
//! `restart`, so the run stops on the breakpoints set in between. A stop reported
//! before configurationDone is passed to the editor at configurationDone.
//!
//! Before the adapter ends a session it says why in an output event. A request in
//! flight then gets its error response, and the terminated event comes last.

mod dap;
mod game;

use game::Game;
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io::{self, BufReader};
use std::path::Path;
use std::sync::mpsc::{self, Sender};
use std::time::Duration;

const THREAD: i64 = 1;
/// The only scope, and its variablesReference.
const GAME_SCOPE: i64 = 1;

enum Msg {
    /// A DAP message from the editor, or why a frame did not parse.
    Editor(Result<Value, String>),
    EditorClosed,
    /// A mod event, tagged with the attach it came from.
    GameEvent(u64, Value),
    /// The socket reader ended, with the read error unless the game closed it.
    GameClosed(u64, Option<String>),
}

/// A breakpoint: what the editor asked for and what the mod bound.
struct Bp {
    /// The editor's id.
    id: i64,
    asked: i64,
    /// The mod's id. None when the mod refused it.
    held: Option<i64>,
    /// Line of the bound step. None while unbound.
    bound: Option<i64>,
    message: Option<String>,
}

impl Bp {
    fn dap(&self) -> Value {
        match self.bound {
            Some(line) => json!({"id": self.id, "verified": true, "line": line}),
            None => {
                json!({"id": self.id, "verified": false, "line": self.asked, "message": self.message})
            }
        }
    }

    /// Takes a `break` reply or an entry of a `breakpoints` event.
    fn bind(&mut self, b: &Value) {
        self.held = b["breakpoint"].as_i64();
        self.bound = b["line"].as_i64().filter(|_| b["bound"] == true);
        self.message = match self.bound {
            Some(_) => None,
            None => Some("no step at or after this line".into()),
        };
    }
}

struct Adapter {
    /// seq of the last message sent to the editor.
    seq: i64,
    /// Sender handed to each attach's socket reader.
    events: Sender<Msg>,
    game: Option<Game>,
    /// Attach counter. Events from an earlier attach are ignored.
    attaches: u64,
    /// Breakpoints by file path.
    breaks: BTreeMap<String, Vec<Bp>>,
    next_bp: i64,
    /// The latest stopped event or status reply.
    here: Value,
    /// The last gotoTargets offer: id, file, line.
    goto: Option<(i64, String, i64)>,
    next_target: i64,
    /// configurationDone has been handled for this attach.
    configured: bool,
    /// This attach loaded a movie, for configurationDone to start.
    loaded: bool,
    /// The game is lost and the terminated event is still to send.
    ending: bool,
}

fn main() {
    // The editor shows no stderr, so a panic goes to its console.
    std::panic::set_hook(Box::new(|info| {
        let body =
            json!({"category": "stderr", "output": format!("mina-tas-dap failed: {info}\n")});
        dap::write_frame(&json!({"seq": 0, "type": "event", "event": "output", "body": body}));
    }));
    let (tx, rx) = mpsc::channel();
    let editor = tx.clone();
    std::thread::spawn(move || {
        let mut stdin = BufReader::new(io::stdin().lock());
        while let Some(frame) = dap::read_frame(&mut stdin) {
            let _ = editor.send(Msg::Editor(frame));
        }
        let _ = editor.send(Msg::EditorClosed);
    });

    let mut a = Adapter {
        seq: 0,
        events: tx,
        game: None,
        attaches: 0,
        breaks: BTreeMap::new(),
        next_bp: 1,
        here: json!({}),
        goto: None,
        next_target: 1,
        configured: false,
        loaded: false,
        ending: false,
    };
    for msg in rx {
        match msg {
            Msg::Editor(Ok(req)) => a.request(&req),
            Msg::Editor(Err(why)) => {
                a.output(format!("ignored a message from the editor: {why}"), None)
            }
            Msg::EditorClosed => {
                a.clear_breakpoints();
                break;
            }
            Msg::GameEvent(n, ev) if n == a.attaches => a.game_event(&ev),
            Msg::GameClosed(n, why) if n == a.attaches && a.game.is_some() => match why {
                None => a.lose_game("the game closed the connection, so it has exited or crashed"),
                Some(e) => a.lose_game(&format!("reading from the game failed ({e})")),
            },
            Msg::GameEvent(..) | Msg::GameClosed(..) => {}
        }
        // After the response to the request that lost the game.
        if std::mem::take(&mut a.ending) {
            a.event("terminated", json!({}));
        }
    }
}

fn text(v: &Value) -> String {
    match v {
        Value::String(s) => s.clone(),
        other => other.to_string(),
    }
}

/// An event's file and line, when it names a file.
fn place(ev: &Value) -> Option<(&str, i64)> {
    let file = ev["file"].as_str().filter(|f| !f.is_empty())?;
    Some((file, ev["line"].as_i64().unwrap_or(0).max(1)))
}

/// Messages to the editor.
impl Adapter {
    fn send(&mut self, mut msg: Value) {
        self.seq += 1;
        msg["seq"] = json!(self.seq);
        dap::write_frame(&msg);
    }

    fn event(&mut self, name: &str, body: Value) {
        self.send(json!({"type": "event", "event": name, "body": body}));
    }

    fn respond(&mut self, req: &Value, result: Result<Value, String>) {
        let mut msg = json!({
            "type": "response",
            "request_seq": req["seq"],
            "command": req["command"],
            "success": result.is_ok(),
        });
        match result {
            Ok(body) => msg["body"] = body,
            Err(e) => msg["message"] = json!(e),
        }
        self.send(msg);
    }

    /// Writes a line to the debug console as an error.
    fn fault(&mut self, line: &str) {
        self.event(
            "output",
            json!({"category": "stderr", "output": format!("{line}\n")}),
        );
    }

    /// Writes a line to the debug console, linked to a file and line when given.
    fn output(&mut self, line: String, at: Option<(&str, i64)>) {
        let mut body = json!({"category": "console", "output": line + "\n"});
        if let Some((file, line)) = at {
            body["source"] = json!({"path": file});
            body["line"] = json!(line);
        }
        self.event("output", body);
    }

    /// Tells the editor the game is stopped, from a stopped event or a status reply.
    fn stopped(&mut self, at: &Value) {
        self.here = at.clone();
        let why = at["reason"].as_str().unwrap_or("");
        let first = why.split(' ').next().unwrap_or("");
        let reason = match first {
            "breakpoint" | "step" | "pause" => first,
            "seek" => "goto",
            "assert" => "exception",
            _ => "pause",
        };
        let mut body = json!({"reason": reason, "threadId": THREAD, "allThreadsStopped": true});
        // DAP has no word for this reason, so show the mod's.
        if reason != first {
            body["description"] = json!(format!("{} ({why})", text(&at["state"])));
            body["text"] = json!(why);
        }
        self.event("stopped", body);
    }
}

/// Commands to the game.
impl Adapter {
    /// Ends the session: the game is gone or not answering. The main loop sends
    /// the terminated event.
    fn lose_game(&mut self, why: &str) {
        self.game = None;
        self.fault(&format!("{why}. The session ends here."));
        self.ending = true;
    }

    /// Sends one command and returns its reply, which may be an error reply. No
    /// reply ends the session.
    fn reply(&mut self, cmd: &str) -> Result<Value, String> {
        let Some(game) = &mut self.game else {
            return Err("not connected to the game".into());
        };
        let reply = game.call(cmd);
        if let Err(why) = &reply {
            self.lose_game(why);
        }
        reply
    }

    /// Like `reply`, with an error reply turned into an error.
    fn command(&mut self, cmd: &str) -> Result<Value, String> {
        let reply = self.reply(cmd)?;
        match reply.get("error") {
            Some(e) => Err(text(e)),
            None => Ok(reply),
        }
    }

    /// Sends a command and answers the request with an empty body or the error.
    fn relay(&mut self, req: &Value, cmd: &str) {
        let r = self.command(cmd).map(|_| json!({}));
        self.respond(req, r);
    }
}

/// Requests from the editor.
impl Adapter {
    fn request(&mut self, req: &Value) {
        let args = &req["arguments"];
        match req["command"].as_str().unwrap_or("") {
            "initialize" => {
                let caps = json!({
                    "supportsConfigurationDoneRequest": true,
                    "supportsStepBack": true,
                    "supportsRestartRequest": true,
                    "supportsGotoTargetsRequest": true,
                    "supportsTerminateRequest": true,
                });
                self.respond(req, Ok(caps));
            }
            "attach" | "launch" => {
                let r = self.attach(args);
                let attached = r.is_ok();
                if let Err(why) = &r {
                    self.game = None;
                    // Said already when the game was lost.
                    if !self.ending {
                        self.fault(&format!("attach failed: {why}"));
                    }
                }
                self.respond(req, r.map(|()| json!({})));
                if attached {
                    self.event("initialized", json!({}));
                }
            }
            "setBreakpoints" => {
                let r = self.set_breakpoints(args);
                self.respond(req, r);
            }
            "setExceptionBreakpoints" => self.respond(req, Ok(json!({}))),
            "configurationDone" => {
                self.respond(req, Ok(json!({})));
                self.configuration_done();
            }
            "threads" => {
                let threads = json!({"threads": [{"id": THREAD, "name": "movie"}]});
                self.respond(req, Ok(threads));
            }
            "stackTrace" => {
                if let Ok(status) = self.command("status") {
                    self.here = status;
                }
                let frame = self.frame();
                self.respond(req, Ok(json!({"stackFrames": [frame], "totalFrames": 1})));
            }
            "scopes" => {
                let scopes = json!({"scopes": [{"name": "Game", "variablesReference": GAME_SCOPE, "expensive": false}]});
                self.respond(req, Ok(scopes));
            }
            "variables" => {
                let vars = if args["variablesReference"] == GAME_SCOPE {
                    self.variables()
                } else {
                    Vec::new()
                };
                self.respond(req, Ok(json!({"variables": vars})));
            }
            "continue" => {
                let r = self
                    .command("play")
                    .map(|_| json!({"allThreadsContinued": true}));
                self.respond(req, r);
            }
            "pause" => self.relay(req, "pause"),
            "next" | "stepIn" | "stepOut" => self.relay(req, "step 1"),
            "stepBack" => self.relay(req, "step -1"),
            // The mod fast forwards to the last breakpoint after a restart.
            "reverseContinue" | "restart" => self.relay(req, "restart"),
            "gotoTargets" => {
                let targets = self.goto_targets(args);
                self.respond(req, Ok(targets));
            }
            "goto" => match self.goto.clone() {
                Some((id, path, line)) if args["targetId"] == id => {
                    self.relay(req, &format!("seek {path}:{line}"))
                }
                _ => self.respond(
                    req,
                    Err("that goto target is not the one last offered".into()),
                ),
            },
            "evaluate" => {
                let r = if args["context"] == "repl" {
                    self.reply(args["expression"].as_str().unwrap_or("").trim())
                        .map(|r| json!({"result": r.to_string(), "variablesReference": 0}))
                } else {
                    Err("only the debug console evaluates, as a socket command".into())
                };
                self.respond(req, r);
            }
            "disconnect" => {
                self.clear_breakpoints();
                self.respond(req, Ok(json!({})));
                std::process::exit(0);
            }
            "terminate" => {
                self.respond(req, Ok(json!({})));
                self.event("terminated", json!({}));
            }
            other => self.respond(req, Err(format!("{other} is not supported"))),
        }
    }

    fn attach(&mut self, args: &Value) -> Result<(), String> {
        self.game = None;
        // Breakpoints belong to the connection they were set on.
        self.breaks.clear();
        self.attaches += 1;
        self.configured = false;
        self.loaded = false;

        let host = args["host"].as_str().unwrap_or("127.0.0.1");
        let port = args["port"].as_u64().unwrap_or(27777);
        let port = u16::try_from(port).map_err(|_| format!("{port} is not a port"))?;
        let patience = args["replyTimeout"]
            .as_f64()
            .and_then(|secs| Duration::try_from_secs_f64(secs).ok())
            .filter(|d| !d.is_zero())
            .unwrap_or(Duration::from_secs(30));
        let events = self.events.clone();
        self.game = Some(Game::connect(host, port, patience, self.attaches, events)?);

        if let Some(movie) = args["movie"].as_str().filter(|m| !m.is_empty()) {
            // The mod resolves relative paths against the game's directory, so make
            // it absolute here.
            let movie = std::path::absolute(movie).map_err(|e| format!("{movie}: {e}"))?;
            self.command(&format!("load {}", movie.display()))?;
            // Hold at the top until the editor has set its breakpoints.
            self.command("pause")?;
            self.loaded = true;
        }
        Ok(())
    }

    /// Starts the movie the attach loaded, or reports a game already stopped.
    fn configuration_done(&mut self) {
        self.configured = true;
        if self.loaded {
            // A restart fast forwards to the last breakpoint, or plays if there is none.
            if let Err(e) = self.command("restart")
                && !self.ending
            {
                self.fault(&format!("the movie did not start: {e}"));
            }
        } else if let Ok(status) = self.command("status")
            && matches!(status["state"].as_str(), Some("paused" | "held"))
        {
            // The mod sends no event for a stop already in effect.
            self.stopped(&status);
        }
    }

    fn goto_targets(&mut self, args: &Value) -> Value {
        let path = args["source"]["path"].as_str().unwrap_or("");
        let line = args["line"].as_i64().unwrap_or(0);
        let name = Path::new(path).file_name().unwrap_or_default();
        let label = format!("{}:{line}", name.to_string_lossy());
        let id = self.next_target;
        self.next_target += 1;
        self.goto = Some((id, path.to_string(), line));
        json!({"targets": [{"id": id, "label": label, "line": line}]})
    }

    fn frame(&self) -> Value {
        let h = &self.here;
        let name = format!("tick {} (movie tick {})", h["tick"], h["movie_tick"]);
        let file = h["file"].as_str().unwrap_or("");
        let line = h["line"].as_i64().unwrap_or(0);
        let mut f = json!({"id": 1, "name": name, "line": line, "column": 1});
        if !file.is_empty() && line > 0 {
            f["source"] = json!({"path": file});
        }
        f
    }

    /// The fields of `here`, FIRST ones first.
    fn variables(&self) -> Vec<Value> {
        const FIRST: [&str; 11] = [
            "tick",
            "movie_tick",
            "room",
            "room_clock",
            "position",
            "hash",
            "state",
            "reason",
            "rate",
            "movie",
            "errors",
        ];
        // The frame shows file and line. `position` replaces x and y.
        const HIDDEN: [&str; 4] = ["ok", "event", "file", "line"];
        let mut fields = self.here.as_object().cloned().unwrap_or_default();
        if let (Some(x), Some(y)) = (fields.remove("x"), fields.remove("y")) {
            fields.insert("position".into(), json!(format!("({x}, {y})")));
        }
        for k in HIDDEN {
            fields.remove(k);
        }
        let var =
            |k: &str, v: &Value| json!({"name": k, "value": text(v), "variablesReference": 0});
        let mut vars = Vec::new();
        for k in FIRST {
            if let Some(v) = fields.remove(k) {
                vars.push(var(k, &v));
            }
        }
        vars.extend(fields.iter().map(|(k, v)| var(k, v)));
        vars
    }
}

/// Breakpoints.
impl Adapter {
    fn add_breakpoint(&mut self, path: &str, bp: &mut Bp) {
        match self.command(&format!("break {path}:{}", bp.asked)) {
            Ok(r) => bp.bind(&r),
            Err(e) => (bp.held, bp.bound, bp.message) = (None, None, Some(e)),
        }
    }

    fn unbreak(&mut self, bps: &[Bp]) {
        for held in bps.iter().filter_map(|bp| bp.held) {
            let _ = self.command(&format!("unbreak {held}"));
        }
    }

    fn clear_breakpoints(&mut self) {
        for bps in std::mem::take(&mut self.breaks).into_values() {
            self.unbreak(&bps);
        }
    }

    /// Sets one file's breakpoints to the lines the editor lists. A line that
    /// already has one keeps it and its id.
    fn set_breakpoints(&mut self, args: &Value) -> Result<Value, String> {
        let path = args["source"]["path"]
            .as_str()
            .ok_or("the source has no path")?
            .to_string();
        let asked: Vec<i64> = args["breakpoints"]
            .as_array()
            .map(|a| a.iter().filter_map(|b| b["line"].as_i64()).collect())
            .unwrap_or_default();
        let mut old = self.breaks.remove(&path).unwrap_or_default();
        let mut now = Vec::new();
        for line in asked {
            if let Some(i) = old.iter().position(|bp| bp.asked == line) {
                now.push(old.remove(i));
                continue;
            }
            let mut bp = Bp {
                id: self.next_bp,
                asked: line,
                held: None,
                bound: None,
                message: None,
            };
            self.next_bp += 1;
            self.add_breakpoint(&path, &mut bp);
            now.push(bp);
        }
        self.unbreak(&old);
        let body: Vec<Value> = now.iter().map(Bp::dap).collect();
        self.breaks.insert(path, now);
        Ok(json!({"breakpoints": body}))
    }

    /// Applies the mod's breakpoint list after a reload. A breakpoint the mod does
    /// not hold is asked for again, since the new movie may have a step for it.
    /// Tells the editor about each one that changed.
    fn rebind_breakpoints(&mut self, list: &Value) {
        let list = list.as_array().map(Vec::as_slice).unwrap_or_default();
        let mut breaks = std::mem::take(&mut self.breaks);
        for (path, bps) in &mut breaks {
            for bp in bps {
                let before = bp.dap();
                let entry = bp
                    .held
                    .and_then(|held| list.iter().find(|b| b["breakpoint"] == held));
                match entry {
                    Some(b) => bp.bind(b),
                    None => self.add_breakpoint(path, bp),
                }
                if bp.dap() != before {
                    self.event(
                        "breakpoint",
                        json!({"reason": "changed", "breakpoint": bp.dap()}),
                    );
                }
            }
        }
        self.breaks = breaks;
    }
}

/// Events from the mod.
impl Adapter {
    fn game_event(&mut self, ev: &Value) {
        match ev["event"].as_str().unwrap_or("") {
            // Stops and runs are not reported before configurationDone.
            "stopped" if !self.configured => self.here = ev.clone(),
            "stopped" => self.stopped(ev),
            "running" if !self.configured => {}
            "running" => self.event(
                "continued",
                json!({"threadId": THREAD, "allThreadsContinued": true}),
            ),
            "error" => {
                let msg = match place(ev) {
                    Some((file, _)) => format!("{file}:{}: {}", ev["line"], text(&ev["message"])),
                    None => text(&ev["message"]),
                };
                self.output(msg, place(ev));
            }
            "reloaded" => self.output(format!("reloaded: {}", text(&ev["message"])), None),
            "breakpoints" => self.rebind_breakpoints(&ev["breakpoints"]),
            "waited" => {
                let msg = format!("{} took {} ticks", text(&ev["command"]), ev["ticks"]);
                self.output(msg, place(ev));
            }
            _ => {}
        }
    }
}
