/*
 * LuCI view for the CAICT speed test. It polls speedtest.status over ubus,
 * renders the gauge ported from the infoscreen plugin, and exposes start/stop
 * plus the backend switch. The root is fixed full-screen over the LuCI shell.
 */
'use strict';
'require view';
'require rpc';
'require ui';

/* ubus methods exported by /usr/share/rpcd/ucode/speedtest.uc. */
const callStatus = rpc.declare({ object: 'speedtest', method: 'status', expect: {} });
const callStart = rpc.declare({ object: 'speedtest', method: 'start', params: [ 'backend' ], expect: {} });
const callStop = rpc.declare({ object: 'speedtest', method: 'stop', expect: {} });
const callBackend = rpc.declare({ object: 'speedtest', method: 'backend', params: [ 'backend' ], expect: {} });

/* Non-linear gauge marks in Mbps; the dial interpolates between them. */
const MARKS = [ 0, 5, 10, 50, 100, 250, 500, 1000 ];
const SEGMENTS = MARKS.length - 1;
/* Gauge geometry in the 196x196 SVG viewBox. */
const SWEEP = 270;
const START = 135;
const RADIUS = 92;
const HUB = 98;
const NEEDLE_TIP = 61;

/* Phase sets used by rendering and polling decisions. */
const BUSY = { CONNECTING: true, PING: true, DOWNLOAD: true, UPLOAD: true };
const RUNNING = { CONNECTING: true, PING: true, DOWNLOAD: true, UPLOAD: true };
const METERED = { DOWNLOAD: true, UPLOAD: true };

/* Resolved once per render; LuCI reloads the module when the language changes. */
const ZH = (L.env.lang || '').toLowerCase().indexOf('zh') === 0;

/* Returns the Chinese or English string for the current LuCI language. */
function t(zh, en) {
	return ZH ? zh : en;
}

/* Latest speedtest.status response, merged into the view state. */
let state = {
	phase: 'IDLE', backend: 'global', installed: false,
	isp: '', ip: '', sponsor: '', server: '',
	ping_ms: 0, jitter_ms: 0, download_mbps: 0, upload_mbps: 0,
	current_mbps: 0, progress: 0, error: null
};
/* DOM/render bookkeeping: root, gauge marks, polling, dialogs, animation. */
let rootEl = null;
let markViews = [];
let pollTimer = null;
let pollInFlight = false;
let destroyed = false;
let startGraceUntil = 0;
let pending = false;
let dialog = null;
let shown = 0;
let tween = 0;

/* Queries a node inside the app root. */
function q(sel) {
	return rootEl ? rootEl.querySelector(sel) : null;
}

/* Formats a non-negative value, or an em dash when unset. */
function fmt(value, digits) {
	return value > 0 ? value.toFixed(digits) : '—';
}

/* Maps a backend id to its display label. */
function backendLabel(id) {
	return id === 'global' ? t('全球网测', 'CAICT') : (id || '—');
}

/* Converts a gauge angle and radius to SVG coordinates. */
function polar(degrees, radius) {
	let a = degrees * Math.PI / 180;
	return { x: HUB + radius * Math.cos(a), y: HUB + radius * Math.sin(a) };
}

/* Builds an SVG arc path for the gauge. */
function arcPath(from, to, radius) {
	let sweep = to - from;
	if (!(sweep > 0.01))
		return '';
	let a = polar(from, radius);
	let b = polar(to, radius);
	let large = sweep > 180 ? 1 : 0;
	return `M${a.x.toFixed(2)} ${a.y.toFixed(2)}A${radius} ${radius} 0 ${large} 1 ${b.x.toFixed(2)} ${b.y.toFixed(2)}`;
}

/* Creates an SVG element with the given attributes. */
function svgEl(name, attrs) {
	let node = document.createElementNS('http://www.w3.org/2000/svg', name);
	for (let key in attrs)
		node.setAttribute(key, attrs[key]);
	return node;
}

/* Builds the static gauge arc and tick labels. */
function buildGauge() {
	let bg = q('#st-gauge-bg');
	if (!bg)
		return;
	bg.setAttribute('d', arcPath(START, START + SWEEP, RADIUS));
	let box = q('#st-gauge-marks');
	markViews = [];
	for (let i = 0; i <= SEGMENTS; i++) {
		let at = polar(START + SWEEP * i / SEGMENTS, 71);
		let mark = svgEl('text', {
			'class': 'st-mark',
			x: at.x.toFixed(2),
			y: at.y.toFixed(2)
		});
		mark.textContent = String(MARKS[i]);
		box.appendChild(mark);
		markViews.push(mark);
	}
}

/* Points the needle at the current speed. */
function paintNeedle(degrees) {
	let tip = polar(degrees, NEEDLE_TIP);
	let a = degrees * Math.PI / 180;
	let dx = Math.cos(a), dy = Math.sin(a);
	let needle = q('#st-needle');
	if (!needle)
		return;
	needle.setAttribute('points',
		`${tip.x.toFixed(2)},${tip.y.toFixed(2)} ` +
		`${(HUB - dy * 4).toFixed(2)},${(HUB + dx * 4).toFixed(2)} ` +
		`${(HUB + dy * 4).toFixed(2)},${(HUB - dx * 4).toFixed(2)}`);
}

/* Maps Mbps onto the non-linear tick scale (0..1). */
function speedToNorm(mbps) {
	if (!(mbps > 0))
		return 0;
	for (let i = 0; i < SEGMENTS; i++) {
		if (mbps < MARKS[i + 1])
			return (i + (mbps - MARKS[i]) / (MARKS[i + 1] - MARKS[i])) / SEGMENTS;
	}
	return 1;
}

/* Shows the live rate or ping inside the dial. */
function paintReadout() {
	let value = '···';
	let unit = '';
	if (METERED[state.phase]) {
		value = shown >= 100 ? shown.toFixed(0) : shown.toFixed(1);
		unit = state.phase === 'UPLOAD' ? '↑ Mbps' : '↓ Mbps';
	}
	else if (state.phase === 'PING') {
		value = state.ping_ms > 0 ? String(Math.round(state.ping_ms)) : '···';
		unit = t('延迟 ms', 'Ping ms');
	}
	else if (state.phase === 'CONNECTING') {
		unit = t('连接服务器', 'Connecting');
	}
	let valueEl = q('#st-readout-value');
	let unitEl = q('#st-readout-unit');
	if (valueEl)
		valueEl.textContent = value;
	if (unitEl)
		unitEl.textContent = unit;
}

/* Repaints the arc, ticks, needle and readout. */
function paintGauge() {
	let at = speedToNorm(shown);
	let degrees = START + SWEEP * at;
	let arc = q('#st-gauge-arc');
	if (arc)
		arc.setAttribute('d', arcPath(START, degrees, RADIUS));
	markViews.forEach(function(mark, i) {
		mark.classList.toggle('on', i / SEGMENTS <= at);
	});
	paintNeedle(degrees);
	paintReadout();
}

/* Animates the displayed rate toward the target. */
function showRate(target) {
	cancelAnimationFrame(tween);
	tween = 0;
	if (!(target > 0))
		target = 0;
	if (Math.abs(target - shown) < 0.05) {
		shown = target;
		paintGauge();
		return;
	}
	let from = shown;
	let started = 0;
	function step(now) {
		if (!started)
			started = now;
		let k = Math.min(1, (now - started) / 300);
		shown = from + (target - from) * (1 - Math.pow(1 - k, 3));
		paintGauge();
		if (k < 1)
			tween = requestAnimationFrame(step);
	}
	tween = requestAnimationFrame(step);
}

/* Renders the whole view from the current state. */
function paint() {
	if (!rootEl)
		return;
	rootEl.dataset.phase = state.phase;
	let busy = !!BUSY[state.phase];

	let download = q('#st-download');
	let upload = q('#st-upload');
	let ping = q('#st-ping');
	let jitter = q('#st-jitter');
	let isp = q('#st-isp');
	let ip = q('#st-ip');
	let sponsor = q('#st-sponsor');
	let server = q('#st-server');
	if (download) download.textContent = fmt(state.download_mbps, 1);
	if (upload) upload.textContent = fmt(state.upload_mbps, 1);
	if (ping) ping.textContent = fmt(state.ping_ms, 0);
	if (jitter) jitter.textContent = fmt(state.jitter_ms, 0);
	if (isp) isp.textContent = state.isp || t('本机网络', 'This network');
	if (ip) ip.textContent = state.ip || '—';
	if (sponsor) sponsor.textContent = state.sponsor || backendLabel(state.backend);
	if (server) server.textContent = state.server || '—';

	let gauge = q('#st-gauge-wrap');
	if (gauge) gauge.hidden = !RUNNING[state.phase];
	let go = q('#st-go');
	if (go) {
		go.hidden = busy;
		go.disabled = pending || !state.installed;
	}
	let readout = q('#st-readout');
	if (readout) readout.hidden = !busy;
	let needle = q('#st-needle-group');
	if (needle) {
		/* SVG elements do not reflect the hidden IDL property; toggle the attribute. */
		if (METERED[state.phase])
			needle.removeAttribute('hidden');
		else
			needle.setAttribute('hidden', '');
	}

	let error = q('#st-error');
	if (error) {
		let show = state.phase === 'FAILED' && state.error;
		error.hidden = !show;
		error.textContent = show ? state.error : '';
	}

	let progress = q('#st-progress');
	if (progress)
		progress.style.width = Math.round((state.progress || 0) * 100) + '%';
	let track = q('#st-progress-track');
	if (track) track.hidden = !busy;

	let backendBtn = q('#st-backend');
	if (backendBtn) backendBtn.disabled = busy || pending;

	let modal = q('#st-backend-modal');
	if (modal) modal.hidden = dialog !== 'backend';
	let current = q('#st-backend-global');
	if (current) current.classList.toggle('current', state.backend === 'global');

	paintGauge();
	showRate(METERED[state.phase] ? state.current_mbps : 0);
}

/* Schedules the next status poll (250 ms busy, 2 s idle). */
function schedulePoll(delay) {
	if (destroyed || !rootEl || !document.body.contains(rootEl))
		return;
	clearTimeout(pollTimer);
	let wait = delay;
	if (wait == null)
		/* While the daemon is starting, poll fast even if state is still IDLE. */
		wait = BUSY[state.phase] ? 250 : (Date.now() < startGraceUntil ? 250 : 2000);
	pollTimer = setTimeout(pollNow, wait);
}

/* Merges a status response, repaints and schedules the next poll. */
function applyStatus(next) {
	if (!next || typeof next !== 'object') {
		schedulePoll(2000);
		return;
	}
	let previous = state.phase;
	state = Object.assign({}, state, next);
	if (BUSY[previous] && state.phase === 'FAILED' && state.error)
		ui.addNotification(null, E('p', {}, state.error), 'error');
	paint();
	schedulePoll();
}

/* Fetches status once, guarding against overlapping polls. */
function pollNow() {
	if (destroyed)
		return Promise.resolve();
	if (pollInFlight)
		return Promise.resolve();
	pollInFlight = true;
	return callStatus().then(function(next) {
		pollInFlight = false;
		applyStatus(next);
	}).catch(function() {
		pollInFlight = false;
		schedulePoll(2000);
	});
}

/* Runs an RPC action, reports errors and refreshes status. */
function act(fn, args) {
	if (pending)
		return Promise.resolve();
	pending = true;
	paint();
	return Promise.resolve(fn.apply(null, args || [])).then(function(result) {
		if (result && result.ok === false)
			throw new Error(result.error || t('操作失败', 'Action failed'));
		return pollNow();
	}).catch(function(err) {
		ui.addNotification(null, E('p', {}, err.message || String(err)), 'error');
	}).then(function() {
		pending = false;
		paint();
	});
}

/* Closes the backend sheet. */
function closeDialog() {
	dialog = null;
	paint();
}

/* Opens the backend sheet when the test is idle. */
function openBackend() {
	if (pending || BUSY[state.phase])
		return;
	dialog = 'backend';
	paint();
}

/* Starts a test, or explains that speedtestd is missing. */
function begin() {
	if (pending || BUSY[state.phase])
		return;
	if (!state.installed) {
		ui.addNotification(null,
			E('p', {}, t('speedtestd 未安装，请先安装对应的软件包。',
				'speedtestd is not installed; install the speedtestd package first.')),
			'error');
		return;
	}
	/* Poll quickly for 3 s to cover procd's start latency. */
	startGraceUntil = Date.now() + 3000;
	act(callStart, [ state.backend || 'global' ]);
}

/* Stops the running test. */
function stopRun() {
	act(callStop, []);
}

/* Switches the backend; only global is implemented. */
function chooseBackend(id) {
	if (id === state.backend) {
		closeDialog();
		return;
	}
	/* Only the CAICT backend exists in this version. */
	if (id !== 'global') {
		ui.addNotification(null,
			E('p', {}, t('speedtest.net 后端尚未实现。', 'The speedtest.net backend is not implemented yet.')),
			'warning');
		return;
	}
	act(callBackend, [ id ]).then(closeDialog);
}

/* Returns to the previous LuCI page. */
function goBack() {
	if (window.history.length > 1)
		window.history.back();
	else
		window.location.href = L.url('admin/status/overview');
}

/* Keyboard shortcuts: Enter starts, Escape closes the sheet. */
function onKey(ev) {
	if (dialog) {
		if (ev.key === 'Escape') {
			closeDialog();
			ev.preventDefault();
		}
		return;
	}
	if (ev.key === 'Enter' && !BUSY[state.phase] && !pending) {
		begin();
		ev.preventDefault();
	}
}

/* Stops polling when the page is hidden. */
function cleanup() {
	destroyed = true;
	clearTimeout(pollTimer);
	document.removeEventListener('keydown', onKey);
}

/* Adds the view stylesheet once. */
function injectCss() {
	if (document.querySelector('link[data-speedtest-css]'))
		return;
	document.head.appendChild(E('link', {
		'data-speedtest-css': '1',
		'rel': 'stylesheet',
		'href': L.resource('view/speedtest/speedtest.css')
	}));
}

/* Builds the full-screen DOM and the static SVG. */
function build() {
	let root = E('div', { 'class': 'speedtest-app', 'data-phase': 'IDLE' }, [
		E('button', { 'class': 'st-exit', 'type': 'button', 'title': t('返回', 'Back'), 'click': goBack }, '×'),
		E('main', { 'class': 'st-screen' }, [
			E('section', { 'class': 'st-headlines' }, [
				E('div', { 'class': 'st-headline' }, [
					E('div', { 'class': 'st-headline-label' }, [
						E('span', { 'class': 'st-arrow' }, '↓'),
						E('span', {}, t('下载', 'Download')),
						E('span', { 'class': 'st-unit' }, 'Mbps')
					]),
					E('output', { 'class': 'st-headline-value', 'id': 'st-download' }, '—')
				]),
				E('div', { 'class': 'st-headline' }, [
					E('div', { 'class': 'st-headline-label' }, [
						E('span', { 'class': 'st-arrow up' }, '↑'),
						E('span', {}, t('上传', 'Upload')),
						E('span', { 'class': 'st-unit' }, 'Mbps')
					]),
					E('output', { 'class': 'st-headline-value', 'id': 'st-upload' }, '—')
				])
			]),
			E('section', { 'class': 'st-stats' }, [
				E('div', { 'class': 'st-stat' }, [
					E('span', { 'class': 'st-stat-label' }, t('延迟', 'Ping')),
					E('output', { 'class': 'st-stat-value', 'id': 'st-ping' }, '—'),
					E('span', { 'class': 'st-stat-unit' }, 'ms')
				]),
				E('div', { 'class': 'st-stat' }, [
					E('span', { 'class': 'st-stat-label' }, t('抖动', 'Jitter')),
					E('output', { 'class': 'st-stat-value', 'id': 'st-jitter' }, '—'),
					E('span', { 'class': 'st-stat-unit' }, 'ms')
				])
			]),
			E('section', { 'class': 'st-dial' }, [
				E('div', { 'class': 'st-gauge-wrap', 'id': 'st-gauge-wrap' }),
				E('button', { 'class': 'st-go', 'id': 'st-go', 'type': 'button', 'click': begin },
					t('开始', 'GO')),
				E('div', { 'class': 'st-readout', 'id': 'st-readout', 'hidden': true }, [
					E('output', { 'class': 'st-readout-value', 'id': 'st-readout-value' }, '···'),
					E('span', { 'class': 'st-readout-unit', 'id': 'st-readout-unit' }, '')
				])
			]),
			E('div', { 'class': 'st-progress-track', 'id': 'st-progress-track', 'hidden': true }, [
				E('div', { 'class': 'st-progress-bar', 'id': 'st-progress' })
			]),
			E('section', { 'class': 'st-where' }, [
				E('div', { 'class': 'st-info' }, [
					E('span', { 'class': 'st-info-text' }, [
						E('span', { 'class': 'st-info-top', 'id': 'st-isp' }, t('本机网络', 'This network')),
						E('span', { 'class': 'st-info-bottom', 'id': 'st-ip' }, '—')
					])
				]),
				E('button', { 'class': 'st-info', 'id': 'st-backend', 'type': 'button', 'click': openBackend }, [
					E('span', { 'class': 'st-info-text' }, [
						E('span', { 'class': 'st-info-top', 'id': 'st-sponsor' }, '—'),
						E('span', { 'class': 'st-info-bottom', 'id': 'st-server' }, '—')
					])
				])
			]),
			E('div', { 'class': 'st-error', 'id': 'st-error', 'hidden': true })
		]),
		E('div', { 'class': 'st-scrim', 'id': 'st-backend-modal', 'hidden': true }, [
			E('section', { 'class': 'st-sheet', 'role': 'dialog', 'aria-modal': 'true' }, [
				E('strong', {}, t('切换后端', 'Switch backend')),
				E('div', { 'class': 'st-sheet-actions' }, [
					E('button', { 'class': 'st-sheet-button current', 'id': 'st-backend-global', 'type': 'button', 'click': function() { chooseBackend('global'); } },
						t('全球网测', 'CAICT')),
					E('button', { 'class': 'st-sheet-button', 'type': 'button', 'disabled': true },
						'speedtest.net' + t('（未支持）', ' (not supported)')),
					E('button', { 'class': 'st-sheet-button ghost', 'type': 'button', 'click': closeDialog },
						t('取消', 'Cancel'))
				])
			])
		])
	]);

	let wrap = root.querySelector('#st-gauge-wrap');
	wrap.innerHTML =
		'<svg class="st-gauge" viewBox="0 0 196 196" aria-hidden="true">' +
		'<path id="st-gauge-bg" class="st-gauge-bg" fill="none"></path>' +
		'<path id="st-gauge-arc" class="st-gauge-arc" fill="none"></path>' +
		'<g id="st-gauge-marks"></g>' +
		'<g id="st-needle-group" hidden>' +
		'<polygon id="st-needle" class="st-needle"></polygon>' +
		'<circle class="st-hub" cx="98" cy="98" r="7"></circle>' +
		'</g></svg>';

	return root;
}

/* LuCI view entry point: build once and start polling. */
return view.extend({
	render: function() {
		destroyed = false;
		pollInFlight = false;
		pending = false;
		dialog = null;
		shown = 0;
		injectCss();
		rootEl = build();
		buildGauge();
		paint();
		document.removeEventListener('keydown', onKey);
		document.addEventListener('keydown', onKey);
		window.removeEventListener('pagehide', cleanup);
		window.addEventListener('pagehide', cleanup);
		pollNow();
		return rootEl;
	}
});