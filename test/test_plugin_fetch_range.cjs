'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = fs.readFileSync(path.join(__dirname, '../src/network/html/js/plugin-host.js'), 'utf8');

function host(replies) {
  const requests = [];
  const context = {
    console, setTimeout, clearTimeout, encodeURIComponent,
    fetch: async (url, init) => {
      assert.equal(url, '/api/fetch');
      requests.push(JSON.parse(init.body));
      assert.ok(replies.length, 'unexpected extra request');
      const {status, body} = replies.shift();
      return {ok: status >= 200 && status < 300, status, json: async () => body};
    }
  };
  context.window = context;
  vm.createContext(context);
  vm.runInContext(source, context, {filename: 'plugin-host.js'});
  return {api: context.CrossPoint, requests};
}

const partial = () => ({status: 200, body: {complete: false, bytes: 32}});
const ignored = status => ({status, body: {error: 'range unsupported', complete: false, bytes: 32}});
const done = () => ({status: 200, body: {complete: true, bytes: 100}});

for (const status of [200, 502]) {
  test(`bounded caller does not silently restart on HTTP ${status}`, async () => {
    const {api, requests} = host([partial(), ignored(status)]);
    await assert.rejects(api.fetchToSd('p', 'https://a', '/p/file', {}, {}),
      error => /allowUnboundedRestart/.test(error.message) && error.result.bytes === 32);
    assert.equal(requests.length, 2);
    assert.equal(requests[1].offset, 32);
    assert.equal(requests[1].maxBytes, 2 * 1024 * 1024);
  });

  test(`explicit opt-in retries same offset unbounded on HTTP ${status}`, async () => {
    const {api, requests} = host([partial(), ignored(status), done()]);
    const result = await api.fetchToSd('p', 'https://a', '/p/file', {Authorization: 'secret'},
                                       {allowUnboundedRestart: true});
    assert.equal(result.complete, true);
    assert.equal(requests.length, 3);
    assert.equal(requests[2].offset, 32);
    assert.equal(requests[2].maxBytes, 0);
    assert.equal(requests[2].headers.Authorization, 'secret');
  });
}

test('opt-in handles an ignored internal Range on the first request', async () => {
  const {api, requests} = host([{status: 502, body: {error: 'range unsupported', bytes: 12, complete: false}}, done()]);
  const result = await api.fetchToSd('p', 'https://a', '/p/file', {}, {allowUnboundedRestart: true});
  assert.equal(result.complete, true);
  assert.equal(requests[1].offset, 12);
  assert.equal(requests[1].maxBytes, 0);
});

test('opt-in uses verified bytes received before a later ignored Range', async () => {
  const {api, requests} = host([partial(), {status: 502, body: {error: 'range unsupported', bytes: 40, complete: false}}, done()]);
  const result = await api.fetchToSd('p', 'https://a', '/p/file', {}, {allowUnboundedRestart: true});
  assert.equal(result.complete, true);
  assert.equal(requests[2].offset, 40);
  assert.equal(requests[2].maxBytes, 0);
});

test('opt-in does not retry if the device reports a different offset', async () => {
  const {api, requests} = host([partial(), {status: 502, body: {error: 'range unsupported', bytes: 31, complete: false}}]);
  await assert.rejects(api.fetchToSd('p', 'https://a', '/p/file', {}, {allowUnboundedRestart: true}), /range unsupported/);
  assert.equal(requests.length, 2);
});

test('a rejected unbounded retry is surfaced and never retried again', async () => {
  const {api, requests} = host([partial(), ignored(502), {status: 502, body: {error: 'download truncated', complete: false}}]);
  await assert.rejects(api.fetchToSd('p', 'https://a', '/p/file', {}, {allowUnboundedRestart: true}), /download truncated/);
  assert.equal(requests.length, 3);
});

test('non-Range errors remain errors without an unbounded retry', async () => {
  const {api, requests} = host([partial(), {status: 502, body: {error: 'sd write failed', complete: false}}]);
  await assert.rejects(api.fetchToSd('p', 'https://a', '/p/file', {}, {allowUnboundedRestart: true}), /sd write failed/);
  assert.equal(requests.length, 2);
});
