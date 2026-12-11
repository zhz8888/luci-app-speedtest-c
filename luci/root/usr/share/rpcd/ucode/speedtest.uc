#!/usr/bin/ucode
'use strict';

/*
 * rpcd ucode plugin for the CAICT speed test. It is the ubus gateway used by
 * the LuCI view: reads /tmp/speedtest/state.json, starts/stops the procd
 * instance and persists the backend in UCI.
 */

const fs = require('fs');
const uci = require('uci');

/* Paths shared with the C daemon and the procd init script. */
const STATE_PATH = '/tmp/speedtest/state.json';
const PROG = '/usr/bin/speedtestd';
const INIT = '/etc/init.d/speedtest';
let state_seq = 0;

/* Phases that mean a test is in progress. */
const BUSY = {
	CONNECTING: true,
	PING: true,
	DOWNLOAD: true,
	UPLOAD: true
};

/* Backends accepted by this version. */
const BACKENDS = {
	global: true
};

/* Returns true when the speedtestd binary is installed. */
function installed() {
	try {
		return fs.stat(PROG) != null;
	} catch (e) {
		return false;
	}
}

/* Reads and parses the state file; NULL when missing or malformed. */
function read_state() {
	let raw = null;
	try {
		raw = fs.readfile(STATE_PATH);
	} catch (e) {
		return null;
	}
	if (!raw)
		return null;
	try {
		let st = json(raw);
		return type(st) == 'object' ? st : null;
	} catch (e) {
		return null;
	}
}

/* Writes the state through a private temporary file and atomic rename. */
function write_state(st) {
	let text = sprintf('%J\n', st);
	let instance = 0;
	try { instance = fs.stat('/proc/self').ino; } catch (e) {}
	state_seq++;
	let tmp = sprintf('%s.rpcd.%d.%d.%d', STATE_PATH, time(), instance, state_seq);
	try {
		fs.writefile(tmp, text);
		fs.rename(tmp, STATE_PATH);
		return true;
	} catch (e) {
		try { fs.unlink(tmp); } catch (e2) {}
		return false;
	}
}

/* Checks /proc/<pid>/comm so a recycled PID is not mistaken for the daemon. */
function pid_alive(pid) {
	if (!pid)
		return false;
	try {
		let comm = fs.readfile('/proc/' + pid + '/comm');
		return comm != null && trim(comm) == 'speedtestd';
	} catch (e) {
		return false;
	}
}

/* Reads one UCI option, returning NULL on errors. */
function uci_get(section, option) {
	try {
		let ctx = uci.cursor();
		return ctx.get('speedtest', section, option);
	} catch (e) {
		return null;
	}
}

/* Persists the backend in /etc/config/speedtest. */
function set_backend(id) {
	try {
		let ctx = uci.cursor();
		ctx.set('speedtest', 'settings', 'backend', id);
		ctx.commit('speedtest');
		return true;
	} catch (e) {
		return false;
	}
}

/* Runs an init command, drains its output, and returns its exit status. */
function run(command) {
	let handle = fs.popen(command + ' 2>&1', 'r');
	if (!handle)
		return -1;
	handle.read('all');
	return handle.close();
}

/* Returns req.args when present, otherwise an empty object. */
function method_args(req) {
	if (type(req) == 'object' && type(req.args) == 'object')
		return req.args;
	return {};
}

/* Builds the status object and repairs a dead running phase. */
function status() {
	let st = read_state();
	if (!st) {
		st = {
			schema: 1,
			pid: 0,
			phase: 'IDLE',
			backend: uci_get('settings', 'backend') ?? 'global',
			started_at: 0,
			updated_at: 0,
			isp: '',
			ip: '',
			sponsor: '',
			server: '',
			ping_ms: 0,
			jitter_ms: 0,
			download_mbps: 0,
			upload_mbps: 0,
			current_mbps: 0,
			progress: 0,
			error: null,
			failed_phase: null
		};
	}

	/* A killed daemon leaves a running phase behind; repair it on read. */
	if (BUSY[st.phase] && !pid_alive(st.pid)) {
		let latest = read_state();
		if (!latest || (latest.pid == st.pid && latest.phase == st.phase &&
		                latest.started_at == st.started_at)) {
			let phase = st.phase;
			st.phase = 'FAILED';
			st.failed_phase = phase;
			st.error = st.error ?? 'speedtestd exited before finishing';
			st.current_mbps = 0;
			st.updated_at = time();
			if (latest)
				write_state(st);
		} else {
			st = latest;
		}
	}

	if (type(st.backend) != 'string' || !BACKENDS[st.backend])
		st.backend = uci_get('settings', 'backend') ?? 'global';

	st.installed = installed();
	return st;
}

/* Validates the backend, clears the old state and starts procd. */
function start(req) {
	let args = method_args(req);
	let backend = args.backend ?? 'global';

	if (!BACKENDS[backend])
		return { ok: false, error: 'unsupported backend' };
	if (!installed())
		return { ok: false, error: 'speedtestd is not installed' };
	if (BUSY[status().phase])
		return { ok: false, error: 'busy' };
	if (!set_backend(backend))
		return { ok: false, error: 'cannot save the backend' };

	/* Clear the previous result, restoring it if init cannot start. */
	let previous = read_state();
	try { fs.unlink(STATE_PATH); } catch (e) {}
	if (run(INIT + ' start') != 0) {
		if (previous)
			write_state(previous);
		return { ok: false, error: 'cannot start speedtestd' };
	}
	return { ok: true, backend: backend };
}

/* Stops the procd instance; idempotent. */
function stop(req) {
	run(INIT + ' stop');
	return { ok: true };
}

/* Switches the backend while no test is running. */
function backend(req) {
	let args = method_args(req);
	let id = args.backend;

	if (!BACKENDS[id])
		return { ok: false, error: 'unsupported backend' };
	if (BUSY[status().phase])
		return { ok: false, error: 'busy' };
	if (!set_backend(id))
		return { ok: false, error: 'cannot save the backend' };
	return { ok: true, backend: id };
}

/* rpcd ucode plugin export: object -> method -> { args, call }. */
return {
	speedtest: {
		status: {
			call: function() {
				return status();
			}
		},
		start: {
			args: { backend: '' },
			call: function(req) {
				return start(req);
			}
		},
		stop: {
			call: function(req) {
				return stop(req);
			}
		},
		backend: {
			args: { backend: '' },
			call: function(req) {
				return backend(req);
			}
		}
	}
};