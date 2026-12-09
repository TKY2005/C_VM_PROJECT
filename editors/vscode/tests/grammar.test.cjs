const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const path = require('node:path');
const { before, test } = require('node:test');
const textmate = require('vscode-textmate');
const oniguruma = require('vscode-oniguruma');

let grammar;
before(async () => {
  const wasm = readFileSync(require.resolve('vscode-oniguruma/release/onig.wasm'));
  await oniguruma.loadWASM(wasm.buffer.slice(wasm.byteOffset, wasm.byteOffset + wasm.byteLength));
  const registry = new textmate.Registry({
    onigLib: Promise.resolve({ createOnigScanner: patterns => new oniguruma.OnigScanner(patterns),
      createOnigString: value => new oniguruma.OnigString(value) }),
    loadGrammar: async () => textmate.parseRawGrammar(readFileSync(path.join(__dirname, '../syntaxes/tkyc.tmLanguage.json'), 'utf8'), 'tkyc.json'),
  });
  grammar = await registry.loadGrammar('source.tkyc');
});

function scopeAt(line, needle, state = textmate.INITIAL) {
  const tokens = grammar.tokenizeLine(line, state);
  const offset = line.indexOf(needle);
  assert.ok(offset >= 0);
  return { scopes: tokens.tokens.find(token => token.startIndex <= offset && offset < token.endIndex).scopes,
    state: tokens.ruleStack };
}

test('TKYC types, functions, literals, attributes, and comments have scopes', () => {
  assert.ok(scopeAt('__interrupt int32 timer(){ return 0xFF; }', 'int32').scopes.includes('storage.type.tkyc'));
  assert.ok(scopeAt('__interrupt int32 timer(){ return 0xFF; }', 'timer').scopes.includes('entity.name.function.tkyc'));
  assert.ok(scopeAt('__interrupt int32 timer(){ return 0xFF; }', '__interrupt').scopes.includes('keyword.control.tkyc'));
  assert.ok(scopeAt('uint8 value=0b1010;', '0b1010').scopes.includes('constant.numeric.tkyc'));
  assert.ok(scopeAt('uint32 bytes=sizeof(int);', 'sizeof').scopes.includes('keyword.control.tkyc'));
  assert.ok(scopeAt('int sum(int count,...values){}', '...').scopes.includes('keyword.operator.tkyc'));
  assert.ok(scopeAt('// int32 example', 'int32').scopes.includes('comment.line.double-slash.tkyc'));
  assert.ok(scopeAt('char c=\'a\';', "'a'").scopes.includes('string.quoted.single.tkyc'));
});

test('strings protect comment syntax and block comments carry across lines', () => {
  assert.ok(scopeAt('char* text="// hello";', '//').scopes.includes('string.quoted.double.tkyc'));
  const state = grammar.tokenizeLine('/* comment', textmate.INITIAL).ruleStack;
  assert.ok(scopeAt('int32 inside */', 'inside', state).scopes.includes('comment.block.tkyc'));
});

test('bit extraction highlights the range operator and bounds', () => {
  assert.ok(scopeAt('int8 result=value[0 : 5];', ':').scopes.includes('keyword.operator.tkyc'));
  assert.ok(scopeAt('int8 result=value[0 : 5];', '5').scopes.includes('constant.numeric.tkyc'));
  assert.ok(scopeAt('// value[0:5]', ':').scopes.includes('comment.line.double-slash.tkyc'));
});

test('concatenation and whole-value ranges have operator scopes', () => {
  assert.ok(scopeAt('uint32 packed=v[:] @ 0b11;', '@').scopes.includes('keyword.operator.tkyc'));
  assert.ok(scopeAt('uint32 packed=v[:] @ 0b11;', ':').scopes.includes('keyword.operator.tkyc'));
  assert.ok(scopeAt('char* text="a @ b";', '@').scopes.includes('string.quoted.double.tkyc'));
});

test('embedded assembly scopes registers and semicolon comments', () => {
  const state = grammar.tokenizeLine('__asm {', textmate.INITIAL).ruleStack;
  assert.ok(scopeAt('mov eax, 42', 'eax', state).scopes.includes('variable.language.register.tkyc'));
  assert.ok(scopeAt('mov eax, 42 ; comment', 'comment', state).scopes.includes('comment.line.semicolon.tkyc'));
  const ended = grammar.tokenizeLine('}', state).ruleStack;
  assert.ok(scopeAt('int32 next;', 'int32', ended).scopes.includes('storage.type.tkyc'));
});
