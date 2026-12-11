'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const SOURCE = fs.readFileSync(path.join(__dirname, '../../luci/htdocs/luci-static/resources/view/speedtest/overview.js'), 'utf8');

class Element {
	constructor(tag) {
		this.tagName = tag;
		this.children = [];
		this.attributes = {};
		this.dataset = {};
		this.style = {};
		this.hidden = false;
		this.disabled = false;
		this.listeners = {};
		this.classList = { toggle() {} };
	}
	setAttribute(name, value) {
		this.attributes[name] = String(value);
		if (name === 'id')
			this.id = String(value);
		if (name === 'hidden')
			this.hidden = true;
		if (name === 'disabled')
			this.disabled = true;
	}
	removeAttribute(name) {
		delete this.attributes[name];
		if (name === 'hidden')
			this.hidden = false;
	}
	appendChild(child) {
		this.children.push(child);
		return child;
	}
	append(child) {
		this.children.push(child);
	}
	addEventListener(name, fn) {
		(this.listeners[name] ||= []).push(fn);
	}
	click() {
		for (const fn of this.listeners.click || [])
			fn();
	}
	querySelector(selector) {
		if (selector.startsWith('#') && this.id === selector.slice(1))
			return this;
		for (const child of this.children) {
			const found = child.querySelector(selector);
			if (found)
				return found;
		}
		return null;
	}
	set innerHTML(value) {
		for (const match of value.matchAll(/id="([^"]+)"/g)) {
			const child = new Element('svg-part');
			child.id = match[1];
			this.appendChild(child);
		}
	}
}

/* Builds a minimal DOM element with LuCI-style attributes and children. */
function E(tag, attrs, children) {
	const el = new Element(tag);
	for (const [key, value] of Object.entries(attrs || {})) {
		if (typeof value === 'function')
			el.addEventListener(key.replace(/^on/, ''), value);
		else if (key === 'class')
			el.className = value;
		else if (value !== false && value != null)
			el.setAttribute(key, value);
	}
	for (const child of [].concat(children == null ? [] : children)) {
		if (child instanceof Element)
			el.appendChild(child);
		else
			el.appendChild(new Element('#text'));
	}
	return el;
}

/* Loads overview.js in a VM with minimal LuCI/DOM/RPC mocks and renders
 * the requested phase. */
function loadView(phase) {
	const document = {
		createElement: tag => new Element(tag),
		createElementNS: (_ns, tag) => new Element(tag),
		querySelector: () => null,
		head: new Element('head'),
		body: new Element('body'),
		addEventListener() {},
		removeEventListener() {}
	};
	document.body.contains = () => true;
	const window = {
		history: { length: 1 },
		location: { href: '' },
		addEventListener() {},
		removeEventListener() {}
	};
	const calls = { stop: 0, start: 0 };
	const rpc = {
		declare: def => () => {
			if (def.method === 'status')
				return Promise.resolve({ phase, installed: true });
			if (def.method === 'stop')
				calls.stop++;
			if (def.method === 'start')
				calls.start++;
			return Promise.resolve({ ok: true });
		}
	};
	const context = {
		view: { extend: value => value },
		rpc,
		ui: { addNotification() {} },
		L: { resource: value => value, url: value => value },
		E,
		_: value => value,
		document,
		window,
		setTimeout: () => 1,
		clearTimeout() {},
		requestAnimationFrame: () => 1,
		cancelAnimationFrame() {},
		Date,
		Math,
		Promise,
		Object
	};
	const factory = vm.runInNewContext(`(function(view, rpc, ui, L, E, document, window) {\n${SOURCE}\n})`, context);
	const instance = factory(context.view, rpc, context.ui, context.L, E, document, window);
	const root = instance.render();
	return { root, calls, ready: new Promise(resolve => setImmediate(resolve)) };
}

test('running view exposes a working stop button', async () => {
	const { root, calls, ready } = loadView('DOWNLOAD');
	await ready;
	const stop = root.querySelector('#st-stop');
	assert.ok(stop, 'stop button is missing');
	assert.equal(stop.hidden, false);
	assert.equal(root.querySelector('#st-go').hidden, true);
	stop.click();
	await new Promise(resolve => setImmediate(resolve));
	assert.equal(calls.stop, 1);
});

test('idle view keeps the stop button hidden', () => {
	const { root } = loadView('IDLE');
	const stop = root.querySelector('#st-stop');
	assert.ok(stop, 'stop button is missing');
	assert.equal(stop.hidden, true);
	assert.equal(root.querySelector('#st-go').hidden, false);
});
