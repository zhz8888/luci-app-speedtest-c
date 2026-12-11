'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');

const SOURCE = fs.readFileSync(path.join(__dirname, '../../luci/root/usr/share/rpcd/ucode/speedtest.uc'), 'utf8').replace(/^#!.*\n/, '');
const STATE_PATH = '/tmp/speedtest/state.json';

/* Loads speedtest.uc with mocked fs/uci and captures state writes, unlinks,
 * and init-process exit status. */
function loadPlugin(options = {}) {
	let state = options.state || null;
	const files = new Map();
	const writes = [];
	const unlinks = [];
	let closeCalls = 0;
	const mockFs = {
		stat: file => file === '/proc/self' ? { ino: 123 } : {},
		readfile(file) {
			if (file === STATE_PATH) {
				if (state == null)
					throw new Error('missing');
				return state;
			}
			if (file.startsWith('/proc/')) {
				if (options.onProcRead)
					options.onProcRead();
				throw new Error('missing process');
			}
			throw new Error('unexpected read');
		},
		writefile(file, text) {
			writes.push(file);
			files.set(file, text);
			if (file === STATE_PATH)
				state = text;
		},
		rename(from, to) {
			if (options.failRename)
				throw new Error('rename failed');
			state = files.get(from);
			files.delete(from);
		},
		unlink(file) {
			unlinks.push(file);
			if (file === STATE_PATH)
				state = null;
		},
		popen: () => ({
			read: () => '',
			close: () => {
				closeCalls++;
				return options.exitCode || 0;
			}
		})
	};
	const cursor = {
		get: () => 'global',
		set() {},
		commit() {}
	};
	const factory = new Function('require', 'type', 'trim', 'time', 'sprintf', 'json', SOURCE);
	const plugin = factory(
		name => name === 'fs' ? mockFs : { cursor: () => cursor },
		value => value === null ? 'null' : (Array.isArray(value) ? 'array' : typeof value),
		value => value.trim(),
		() => 100,
		(fmt, ...values) => {
			if (fmt === '%J\n')
				return JSON.stringify(values[0]) + '\n';
			if (fmt === '%s.rpcd.%d.%d.%d')
				return `${values[0]}.rpcd.${values[1]}.${values[2]}.${values[3]}`;
			return String(fmt);
		},
		JSON.parse
	);
	return { plugin, writes, unlinks, getState: () => state, setState: value => { state = value; }, getCloseCalls: () => closeCalls };
}

/* Returns a stale running-state snapshot for liveness-repair tests. */
function busyState() {
	return JSON.stringify({ schema: 1, pid: 123, phase: 'DOWNLOAD', backend: 'global', started_at: 1, updated_at: 1 });
}

/* Returns a completed-state snapshot for race-condition tests. */
function doneState() {
	return JSON.stringify({ schema: 1, pid: 123, phase: 'DONE', backend: 'global', started_at: 1, updated_at: 2, upload_mbps: 42 });
}

test('start reports init failure and preserves the previous result', () => {
	const harness = loadPlugin({ state: doneState(), exitCode: 1 });
	const result = harness.plugin.speedtest.start.call({ args: { backend: 'global' } });
	assert.equal(result.ok, false);
	assert.match(result.error, /start/i);
	assert.equal(harness.getCloseCalls(), 1);
	assert.equal(JSON.parse(harness.getState()).phase, 'DONE');
});

test('status does not overwrite a result completed during the PID check', () => {
	let harness;
	harness = loadPlugin({
		state: busyState(),
		onProcRead: () => harness.setState(doneState())
	});
	const result = harness.plugin.speedtest.status.call();
	assert.equal(result.phase, 'DONE');
	assert.equal(JSON.parse(harness.getState()).phase, 'DONE');
	assert.deepEqual(harness.writes, []);
});

test('status repairs in memory when the state disappears during the PID check', () => {
	let harness;
	harness = loadPlugin({
		state: busyState(),
		onProcRead: () => harness.setState(null)
	});
	const result = harness.plugin.speedtest.status.call();
	assert.equal(result.phase, 'FAILED');
	assert.equal(result.failed_phase, 'DOWNLOAD');
	assert.deepEqual(harness.writes, []);
});

test('failed atomic repair leaves the original state intact', () => {
	const harness = loadPlugin({ state: busyState(), failRename: true });
	const result = harness.plugin.speedtest.status.call();
	assert.equal(result.phase, 'FAILED');
	assert.equal(JSON.parse(harness.getState()).phase, 'DOWNLOAD');
	assert.ok(harness.writes.every(file => file !== STATE_PATH));
	assert.ok(harness.writes.every(file => file !== STATE_PATH + '.tmp'));
	assert.ok(harness.unlinks.includes(harness.writes[0]));
});
