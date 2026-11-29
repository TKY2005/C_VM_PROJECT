const vscode = require('vscode');
const assert = require('node:assert/strict');

async function until(check, description) {
  const end = Date.now() + 20000;
  while (Date.now() < end) {
    const value = await check();
    if (value) return value;
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  throw new Error(`Timed out: ${description}`);
}

exports.run = async () => {
  const root = vscode.workspace.workspaceFolders[0].uri;
  const main = await vscode.workspace.openTextDocument(vscode.Uri.joinPath(root, 'main.tkyc'));
  await vscode.window.showTextDocument(main);
  assert.equal(main.languageId, 'tkyc');
  const extension = vscode.extensions.getExtension('tkyc-local.tkyc');
  assert.ok(extension);
  await extension.activate();
  const position = new vscode.Position(1, 22);
  const hover = await until(async () => {
    const result = await vscode.commands.executeCommand('vscode.executeHoverProvider', main.uri, position);
    return result?.length ? result : undefined;
  }, 'compiler-backed hover');
  const hoverText = hover.flatMap(item => item.contents).map(content => typeof content === 'string' ? content : content.value).join('\n');
  assert.ok(hoverText.includes('int32 helper()'), hoverText);
  const definitions = await vscode.commands.executeCommand('vscode.executeDefinitionProvider', main.uri, position);
  assert.equal(definitions.length, 1);
  const normalizePath = value => process.platform === 'win32' ? value.toLowerCase() : value;
  assert.equal(normalizePath(definitions[0].uri.fsPath), normalizePath(vscode.Uri.joinPath(root, 'helper.tkyc').fsPath));
  assert.equal(definitions[0].range.start.character, 6);
  const outline = await vscode.commands.executeCommand('vscode.executeDocumentSymbolProvider', main.uri);
  assert.deepEqual(outline.map(entry => entry.name), ['main']);
  const helper = await vscode.workspace.openTextDocument(vscode.Uri.joinPath(root, 'helper.tkyc'));
  const replace = async text => {
    const edit = new vscode.WorkspaceEdit();
    edit.replace(helper.uri, new vscode.Range(helper.positionAt(0), helper.positionAt(helper.getText().length)), text);
    assert.ok(await vscode.workspace.applyEdit(edit));
  };
  await replace('int32 renamed(){return 8;}\n');
  await until(() => vscode.languages.getDiagnostics(main.uri).some(error => error.message.includes('undefined name: helper')),
    'unsaved import edit invalidates parent diagnostics');
  await replace('int32 helper(){return 8;}\n');
  await until(() => vscode.languages.getDiagnostics(main.uri).length === 0, 'diagnostics clear after correction');
  await vscode.commands.executeCommand('tkyc.restartServer');
  await until(async () => (await vscode.commands.executeCommand('vscode.executeHoverProvider', main.uri, position))?.length,
    'restart reconnects open documents');
  await helper.save();
  const completionDocument = await vscode.workspace.openTextDocument(vscode.Uri.joinPath(root, 'completion.tkyc'));
  await vscode.window.showTextDocument(completionDocument);
  const cursorAfter = text => completionDocument.positionAt(completionDocument.getText().lastIndexOf(text) + text.length);
  const labelOf = item => typeof item.label === 'string' ? item.label : item.label.label;
  const members = await until(async () => {
    const result = await vscode.commands.executeCommand('vscode.executeCompletionItemProvider', completionDocument.uri, cursorAfter('timer.'), '.');
    return result?.items.some(item => labelOf(item) === 'ticks') ? result : undefined;
  }, 'member completion in an unfinished statement');
  assert.ok(members.items.some(item => labelOf(item) === 'seconds'));
  assert.ok(!members.items.some(item => labelOf(item) === 'int32'));
  const locals = await vscode.commands.executeCommand('vscode.executeCompletionItemProvider', completionDocument.uri, cursorAfter(';lo'));
  assert.ok(locals.items.some(item => labelOf(item) === 'local'));
  const signature = await vscode.commands.executeCommand('vscode.executeSignatureHelpProvider', completionDocument.uri, cursorAfter('add(local,'), ',');
  assert.equal(signature.signatures[0].label, 'int32 add(int32 left, int32 right)');
  assert.equal(signature.activeParameter, 1);
  const edit = new vscode.WorkspaceEdit();
  const start = completionDocument.getText().indexOf('ticks');
  edit.replace(completionDocument.uri, new vscode.Range(completionDocument.positionAt(start), completionDocument.positionAt(start + 5)), 'elapsed');
  assert.ok(await vscode.workspace.applyEdit(edit));
  await until(async () => {
    const result = await vscode.commands.executeCommand('vscode.executeCompletionItemProvider', completionDocument.uri, cursorAfter('timer.'), '.');
    return result?.items.some(item => labelOf(item) === 'elapsed') && !result.items.some(item => labelOf(item) === 'ticks');
  }, 'completion reflects unsaved type changes');
  await completionDocument.save();
  console.log('Verified TKYC navigation, diagnostics, restart, scope/member completion, unsaved type edits, and signature help.');
};
