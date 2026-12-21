import * as vscode from 'vscode';
import { existsSync } from 'node:fs';
import * as path from 'node:path';
import { LanguageClient, type LanguageClientOptions, type ServerOptions } from 'vscode-languageclient/node';

let client: LanguageClient | undefined;

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  const output = vscode.window.createOutputChannel('TKYC Language Server', { log: true });
  const watcher = vscode.workspace.createFileSystemWatcher('**/*');
  context.subscriptions.push(output, watcher);
  const start = async (): Promise<void> => {
    const folder = vscode.workspace.workspaceFolders?.[0];
    const sourceFiles = vscode.workspace.getConfiguration('tkyc', folder?.uri).get<string[]>('sourceFiles', [])
      .map(source => {
        if (!source.trim()) throw new Error('tkyc.sourceFiles must contain nonempty file paths.');
        if (path.isAbsolute(source)) return source;
        if (!folder) throw new Error('Relative tkyc.sourceFiles paths require an open workspace folder.');
        return path.resolve(folder.uri.fsPath, source);
      });
    const configured = vscode.workspace.getConfiguration('tkyc').get<string>('serverPath', '').trim();
    const command = configured || context.asAbsolutePath(path.join('server', process.platform === 'win32' ? 'tkyc-lsp.exe' : 'tkyc-lsp'));
    if ((configured && !path.isAbsolute(configured)) || !existsSync(command)) {
      throw new Error(`TKYC language server was not found at ${command}. Build the extension or set tkyc.serverPath to an absolute executable path.`);
    }
    const serverOptions: ServerOptions = { command, args: ['--stdio'] };
    // Imports may use any extension, so changes to imported files must reach the server.
    const clientOptions: LanguageClientOptions = {
      documentSelector: [{ scheme: 'file', language: 'tkyc' }],
      outputChannel: output,
      synchronize: { fileEvents: watcher },
      initializationOptions: { sourceFiles },
    };
    const next = new LanguageClient('tkyc', 'TKYC Language Server', serverOptions, clientOptions);
    try {
      await next.start();
      client = next;
    } catch (error) {
      await next.dispose();
      throw error;
    }
  };
  const report = (error: unknown): void => {
    const message = error instanceof Error ? error.message : String(error);
    output.appendLine(message);
    void vscode.window.showErrorMessage(message);
  };
  let restarting = Promise.resolve();
  context.subscriptions.push(vscode.commands.registerCommand('tkyc.restartServer', () => {
    restarting = restarting.then(async () => {
      try {
        await client?.dispose();
        client = undefined;
        await start();
      } catch (error) { report(error); }
    });
    return restarting;
  }));
  context.subscriptions.push(vscode.workspace.onDidChangeConfiguration(event => {
    if (event.affectsConfiguration('tkyc.serverPath') || event.affectsConfiguration('tkyc.sourceFiles'))
      void vscode.commands.executeCommand('tkyc.restartServer');
  }));
  try { await start(); } catch (error) { report(error); }
}

export async function deactivate(): Promise<void> {
  await client?.dispose();
  client = undefined;
}
