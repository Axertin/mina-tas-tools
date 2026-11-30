# VS Code extension

Highlighting for `.tas` movies, and a debugger of type `mina-tas` that drives the mod through the `mina-tas-dap` adapter in `client/`.

## Install

Download the `.vsix` for your platform from the [latest release](https://github.com/Axertin/mina-tas-engine/releases/latest) and install it, then reload the window:

```sh
code --install-extension mina-tas-win32-x64.vsix   # or mina-tas-linux-x64.vsix
```

In a Remote SSH session, install it from VS Code's own terminal so it lands on the machine the game runs on.

To build it yourself on Linux, run `editor/vscode/install.sh`. It builds the adapter, packs it with this folder into `target/vscode/mina-tas.vsix` and installs that. Set `CODE` to use another VS Code command line.

## Usage

Start the game with the mod, open a movie and press F5. No `launch.json` is needed: with none, F5 on a `.tas` file plays that file. The session loads the open file, sets the editor's breakpoints and restarts the movie. The movie fast forwards to the last breakpoint, or plays from the top when there is none.

- Gutter click: breakpoint
- Step Over: one tick forward
- Step Back: one tick back
- Jump to Cursor: seek to that line
- Reverse Continue, Restart: restart and fast forward to the last breakpoint
- Debug console: sends what you type to the mod as a [socket command](../../docs/protocol.md#commands)
    - Examples: `seek tick 900`, `seek label bridge`, `rate 0.5`

The console shows parse errors with a link to the line, and the tick count of each `waitroom`, `waitcontrol` and `waitstate` as it ends. A failed `assert` stops on its line as an exception.

The [game's hotkeys](../../docs/controls.md) keep working during a session. Saving the movie reloads it in the game, and the breakpoints move with it. Ending the session removes the editor's breakpoints and leaves the game running.

When the adapter ends a session itself (the game closed, stopped answering, or could not be reached), the debug console says why in red before the session goes.

`extension.js` is the only code in the extension. It supplies the F5 configuration above, and it shows an error at startup when `bin/` has no adapter executable, which is what an incomplete install looks like.
