'use strict';

/* Minimal LuCI environment used to render the view in a normal browser. */

const L = {
	env: { lang: 'zh_cn' },
	resource: function(path) {
		return '/luci/htdocs/luci-static/resources/' + path;
	},
	url: function(path) { return '/' + path; }
};

function E(tag, attrs, children) {
	const el = document.createElement(tag);
	if (attrs) {
		for (const key in attrs) {
			const value = attrs[key];
			if (typeof value === 'function')
				el.addEventListener(key.replace(/^on/, ''), value);
			else if (key === 'class' || key === 'className')
				el.className = value;
			else if (value === true)
				el.setAttribute(key, '');
			else if (value !== false && value != null)
				el.setAttribute(key, value);
		}
	}
	if (children != null) {
		const list = Array.isArray(children) ? children : [ children ];
		for (const child of list)
			el.append(child instanceof Node ? child : document.createTextNode(String(child)));
	}
	return el;
}

const ui = {
	addNotification: function(title, message, type) {
		const line = E('div', { 'class': 'harness-notification' }, '[' + type + '] ' + message.textContent);
		document.getElementById('notifications').append(line);
	}
};

const view = { extend: function(obj) { return obj; } };

let state = {
	schema: 1, pid: 4242, phase: 'IDLE', backend: 'global', installed: true,
	isp: 'China Telecom', ip: '203.0.113.7', sponsor: '电信', server: '北京',
	ping_ms: 0, jitter_ms: 0, download_mbps: 0, upload_mbps: 0,
	current_mbps: 0, progress: 0, error: null, failed_phase: null
};

let runTimer = null;

function startMockRun() {
	if (runTimer)
		return;
	state = Object.assign({}, state, {
		phase: 'CONNECTING', error: null, failed_phase: null, progress: 0,
		current_mbps: 0, download_mbps: 0, upload_mbps: 0, ping_ms: 0, jitter_ms: 0
	});
	let elapsed = 0;
	runTimer = setInterval(function() {
		elapsed += 0.25;
		if (elapsed < 1) {
			state.phase = 'CONNECTING';
		}
		else if (elapsed < 2.5) {
			state.phase = 'PING';
			state.progress = (elapsed - 1) / 1.5;
			state.ping_ms = 12 + Math.sin(elapsed * 4) * 2;
			state.jitter_ms = 2.1;
		}
		else if (elapsed < 5.5) {
			state.phase = 'DOWNLOAD';
			state.progress = (elapsed - 2.5) / 3;
			state.current_mbps = 900 + Math.sin(elapsed * 3) * 90;
		}
		else if (elapsed < 8.5) {
			state.phase = 'UPLOAD';
			state.progress = (elapsed - 5.5) / 3;
			state.current_mbps = 460 + Math.sin(elapsed * 3) * 45;
		}
		else {
			state.phase = 'DONE';
			state.progress = 1;
			state.download_mbps = 987.6;
			state.upload_mbps = 468.2;
			state.ping_ms = 12.3;
			state.jitter_ms = 2.1;
			state.current_mbps = 0;
			clearInterval(runTimer);
			runTimer = null;
		}
	}, 250);
}

function stopMockRun() {
	if (runTimer) {
		clearInterval(runTimer);
		runTimer = null;
	}
	state.phase = 'IDLE';
	state.progress = 0;
	state.current_mbps = 0;
}

const rpc = {
	declare: function(def) {
		return function() {
			const args = Array.prototype.slice.call(arguments);
			if (def.method === 'status')
				return Promise.resolve(Object.assign({}, state));
			if (def.method === 'start') {
				startMockRun();
				return Promise.resolve({ ok: true });
			}
			if (def.method === 'stop') {
				stopMockRun();
				return Promise.resolve({ ok: true });
			}
			if (def.method === 'backend') {
				state.backend = args[0] || 'global';
				return Promise.resolve({ ok: true, backend: state.backend });
			}
			return Promise.resolve({});
		};
	}
};

window.harness = {
	fail: function(message) {
		state = Object.assign({}, state, {
			phase: 'FAILED', error: message, failed_phase: 'DOWNLOAD',
			current_mbps: 0, download_mbps: 0
		});
	}
};
