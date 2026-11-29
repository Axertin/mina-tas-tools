// The only code in the extension. F5 on a .tas file plays it when no launch.json says
// otherwise, and a missing debug adapter is reported when the extension starts.
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');

exports.activate = (context) => {
    const adapter = path.join(context.extensionPath, 'bin', process.platform === 'win32' ? 'mina-tas-dap.exe' : 'mina-tas-dap');
    if (!fs.existsSync(adapter)) {
        vscode.window.showErrorMessage(`Mina TAS: the debug adapter is missing at ${adapter}, so no session can start. Install the extension again.`);
    }
    context.subscriptions.push(vscode.debug.registerDebugConfigurationProvider('mina-tas', {
        resolveDebugConfiguration(folder, config) {
            const editor = vscode.window.activeTextEditor;
            // An empty config is F5 with no launch.json.
            if (!config.type && !config.request && !config.name && editor && editor.document.fileName.endsWith('.tas')) {
                return { type: 'mina-tas', request: 'attach', name: 'Play this movie', movie: '${file}' };
            }
            return config;
        },
    }));
};
