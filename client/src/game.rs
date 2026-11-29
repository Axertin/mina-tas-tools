//! The connection to the mod's socket (docs/protocol.md).

use crate::Msg;
use serde_json::Value;
use std::io::{BufRead, BufReader, Write};
use std::net::{Shutdown, TcpStream};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::time::Duration;

const PROTOCOL: i64 = 2;
/// How long `connect` waits for the hello.
const HELLO_WAIT: Duration = Duration::from_secs(5);

pub struct Game {
    sock: TcpStream,
    replies: Receiver<Value>,
    /// Reply timeout.
    patience: Duration,
    /// Id of the last command sent.
    sent: u64,
}

impl Game {
    /// Connects, checks the hello and starts the reader thread. Replies stay here.
    /// Events go to `events`, tagged with `attach`.
    pub fn connect(
        host: &str,
        port: u16,
        patience: Duration,
        attach: u64,
        events: Sender<Msg>,
    ) -> Result<Game, String> {
        let sock = TcpStream::connect((host, port)).map_err(|e| {
            format!(
                "cannot reach the game at {host}:{port} ({e}). Is it running with the mod loaded?"
            )
        })?;
        let reader = BufReader::new(sock.try_clone().map_err(|e| e.to_string())?);
        let (reply_tx, replies) = mpsc::channel();
        std::thread::spawn(move || {
            // Why the reading ended. None is the game closing the socket.
            let mut why = None;
            for line in reader.split(b'\n') {
                let line = match line {
                    Ok(line) => line,
                    Err(e) => {
                        why = Some(e.to_string());
                        break;
                    }
                };
                // Skip a line that is not JSON.
                let Ok(v) = serde_json::from_str::<Value>(&String::from_utf8_lossy(&line)) else {
                    continue;
                };
                // The hello goes to `connect`, which waits where replies arrive.
                if v.get("event").is_some() && v["event"] != "hello" {
                    let _ = events.send(Msg::GameEvent(attach, v));
                } else {
                    let _ = reply_tx.send(v);
                }
            }
            let _ = events.send(Msg::GameClosed(attach, why));
        });
        // Dropped on an error below, which closes the socket and ends the reader.
        let game = Game {
            sock,
            replies,
            patience,
            sent: 0,
        };
        // The wait is on the channel. The socket never has a read timeout, because
        // on Windows one set for the hello stays on the reader's handle.
        let hello = match game.replies.recv_timeout(HELLO_WAIT) {
            Ok(hello) => hello,
            Err(RecvTimeoutError::Timeout) => {
                return Err(format!(
                    "no hello from the game within {} seconds",
                    HELLO_WAIT.as_secs()
                ));
            }
            Err(RecvTimeoutError::Disconnected) => {
                return Err(
                    "the game closed the connection without a hello. It takes four clients at most."
                        .into(),
                );
            }
        };
        if hello["event"] != "hello" {
            return Err(format!("expected a hello, got {hello}"));
        }
        if hello["protocol"] != PROTOCOL {
            return Err(format!(
                "the mod in the game speaks socket protocol {} and this adapter speaks {PROTOCOL}. Rebuild and reinstall whichever is older.",
                hello["protocol"]
            ));
        }
        Ok(game)
    }

    /// Sends one command and waits for its reply, which may be an error reply. Err
    /// means no reply came and the connection is dead.
    pub fn call(&mut self, cmd: &str) -> Result<Value, String> {
        self.sent += 1;
        let id = self.sent.to_string();
        if let Err(e) = self.sock.write_all(format!("@{id} {cmd}\n").as_bytes()) {
            return Err(format!(
                "the game's socket is gone ({e}), so the game has exited or crashed"
            ));
        }
        loop {
            match self.replies.recv_timeout(self.patience) {
                Ok(mut reply) if reply["id"] == id.as_str() => {
                    reply.as_object_mut().map(|o| o.remove("id"));
                    return Ok(reply);
                }
                // Not this command's reply.
                Ok(_) => {}
                Err(RecvTimeoutError::Timeout) => {
                    return Err(format!(
                        "the game did not answer '{cmd}' within {} seconds, so it is hung or stalled. Its socket has been let go",
                        self.patience.as_secs_f64()
                    ));
                }
                Err(RecvTimeoutError::Disconnected) => {
                    return Err(format!(
                        "the game closed the connection before answering '{cmd}', so it has exited or crashed"
                    ));
                }
            }
        }
    }
}

impl Drop for Game {
    /// The reader thread holds a clone of the socket. Shutdown closes both and ends
    /// the thread.
    fn drop(&mut self) {
        let _ = self.sock.shutdown(Shutdown::Both);
    }
}
