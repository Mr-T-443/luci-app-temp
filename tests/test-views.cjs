'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

function makeEl(tag, attrs, children) {
	return {
		tag,
		attrs: attrs || {},
		style: {},
		className: (attrs && attrs.class) || '',
		children: Array.isArray(children) ? children : (children != null ? [children] : []),
		setAttribute(k, v) { this.attrs[k] = String(v); },
		appendChild(c) { this.children.push(c); }
	};
}

function collectTags(node, out) {
	if (!node || typeof node !== 'object') return;
	if (node.tag) out.push(node);
	(node.children || []).forEach((c) => collectTags(c, out));
}

function loadLuciModule(filePath, rpcImpl, uciGetImpl) {
	const code = fs.readFileSync(filePath, 'utf8');
	let exported = null;
	const mods = {
		dom: { content: (el, kids) => { el.children = Array.isArray(kids) ? kids : [kids]; return el; } },
		view: { extend: (obj) => { exported = obj; return obj; } },
		baseclass: { extend: (obj) => { exported = obj; return obj; } },
		rpc: { declare: (spec) => (...args) => Promise.resolve(rpcImpl(spec, args)) },
		poll: {
			add: (fn, iv) => { sandbox._pollFn = fn; sandbox._pollIv = iv; },
			remove: () => { sandbox._pollRemoved = true; }
		},
		uci: {
			load: () => Promise.resolve(),
			get: uciGetImpl || (() => null)
		},
		form: {
			Map: function(cfg, title, desc) {
				this.cfg = cfg; this.title = title; this.desc = desc; this.sections = [];
				this.section = function() {
					const sec = {
						options: [],
						option: function(cls, name, label, descText) {
							const o = { name, label, desc: descText || '', depends: () => {}, cfgvalue: null };
							this.options.push(o);
							return o;
						}
					};
					this.sections.push(sec);
					return sec;
				};
				this.render = function() { return makeEl('div', { class: 'cbi-map' }, this.sections); };
			},
			NamedSection: function() {},
			Flag: function() {},
			Value: function() {},
			DummyValue: function() {}
		}
	};
	const headEl = makeEl('head', {}, []);
	const sandbox = {
		_: (s) => s,
		E: makeEl,
		document: {
			getElementById: () => null,
			querySelector: (sel) => (sel === 'head' ? headEl : null),
			createElementNS: (ns, tag) => makeEl(tag, { xmlns: ns }, []),
			createElement: (tag) => makeEl(tag, {}, [])
		},
		L: {
			env: { resource_version: 'test' },
			resource: (p) => '/luci-static/resources/' + p,
			resolveDefault: (p, def) => Promise.resolve(p).catch(() => def)
		},
		Promise, Date, Math, Number, String, Array, Object, JSON, isNaN
	};
	for (const m of code.matchAll(/^['"]require\s+([A-Za-z0-9_.-]+)['"];?$/gm)) {
		const name = m[1];
		if (!mods[name]) throw new Error(`Unknown LuCI module required: ${name}`);
		sandbox[name] = mods[name];
	}
	vm.runInNewContext(`(function(){\n${code}\n})()`, sandbox, { filename: filePath });
	return { mod: exported, sandbox };
}

const root = path.resolve(__dirname, '..');
const dashPath = path.join(root, 'htdocs/luci-static/resources/view/status/temp/dashboard.js');
const cfgPath = path.join(root, 'htdocs/luci-static/resources/view/status/temp/config.js');
const incPath = path.join(root, 'htdocs/luci-static/resources/view/status/include/26_temp.js');

const FORBIDDEN_STORAGE_RE = /localStorage|sessionStorage|indexedDB|IndexedDB|caches\.|document\.cookie/;

function clone(obj) {
	return JSON.parse(JSON.stringify(obj));
}

const hg323Status = {
	schema: 1,
	ts: 1700000015,
	uptime_s: 3665,
	load: [0.21, 0.18, 0.15],
	cpu_pct: 12.4,
	mem: { total_kb: 131072, avail_kb: 81920, free_kb: 65536, cached_kb: 12288, buffers_kb: 4096 },
	sensors: [
		{ id: 'soc_temp', label: 'RTL9607C SoC Die', chip: 'realtek-thermal', group: 'thermal', source: 'thermal_zone0/temp', kind: 'temp', unit: 'mC', calibrated: true, raw: false, value: 62500, limit_min: 0, limit_max: 85000, limit_crit: 105000, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_temp', label: 'GN25L95 Temp', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, raw: false, value: 44100, limit_min: null, limit_max: 70000, limit_crit: 85000, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_vcc', label: 'GN25L95 Supply', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/in0_input', kind: 'volt', unit: 'mV', calibrated: true, raw: false, value: 3290, limit_min: 3000, limit_max: 3600, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_bias', label: 'GN25L95 Bias', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/curr1_input', kind: 'curr', unit: 'mA', calibrated: true, raw: false, value: 11.2, limit_min: null, limit_max: 90, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_rx', label: 'GN25L95 RX Power', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/power2_input', kind: 'power', unit: 'uW', calibrated: true, raw: false, value: 5, limit_min: 1, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'wifi_2g_raw', label: 'RTL8192FE RF Meter', chip: 'rtl8192fe', group: 'debugfs', source: 'rtl8192fe/phy0/therm', kind: 'raw_therm', unit: 'raw', calibrated: false, raw: true, value: 37, limit_min: null, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'case_fan', label: 'Chassis Fan', chip: 'gpio-fan', group: 'hwmon', source: 'hwmon1/fan1_input', kind: 'fan', unit: 'RPM', calibrated: true, raw: false, value: 1850, limit_min: null, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' }
	],
	net: [{ iface: 'pon0', carrier: 1, rx_bytes: 1048576, tx_bytes: 524288, rx_err: 0, tx_err: 0, rx_drop: 1, tx_drop: 0 }],
	extra: { pon_safety: null, pon: { tx_safety: { tripped: 0, reason: 'ok', trips: 0, max_temp_c: 85, max_bias_ma: 90, pulse_timeout_ms: 500, temp_ok: 1, temp_mc: 44100, bias_ok: 1, bias_ma: 11 }, fec_corr: 42, fec_uncorr: 0, crc8: 0, pbo_cnt: 3 } }
};

function assertClean(json, ctx) {
	assert(!json.includes('NaN'), `${ctx}: must not contain NaN`);
	assert(!json.includes('Infinity'), `${ctx}: must not contain Infinity`);
}

(async () => {
	// 0. Ensure zero forbidden browser storage APIs across owned JS files
	for (const p of [dashPath, cfgPath, incPath]) {
		const src = fs.readFileSync(p, 'utf8');
		assert(!FORBIDDEN_STORAGE_RE.test(src), `${path.basename(p)}: must not reference persistent browser storage APIs`);
	}

	// 1. HG323DAC live-only fixture + ephemeral in-memory session min/max/avg & SVGs
	const rpcMethods = [];
	const ticks = [
		hg323Status,
		(() => {
			const s = clone(hg323Status);
			s.ts = 1700000020;
			s.sensors[0].value = null; // gap
			s.sensors[1].value = 44100; // flatline
			return s;
		})(),
		(() => {
			const s = clone(hg323Status);
			s.ts = 1700000025;
			s.sensors[0].value = 60500;
			s.sensors[1].value = 44100;
			return s;
		})()
	];
	let tickIdx = 0;
	const dash = loadLuciModule(dashPath, (spec) => {
		rpcMethods.push(spec.method);
		assert.strictEqual(spec.method, 'status', `dashboard must only call status RPC, got ${spec.method}`);
		const res = ticks[Math.min(tickIdx, ticks.length - 1)];
		tickIdx += 1;
		return res;
	});
	const tree = dash.mod.render(await dash.mod.load());
	const j = JSON.stringify(tree);
	assertClean(j, 'HG323DAC initial');
	assert(j.includes('62.50 °C') && j.includes('3.290 V') && j.includes('11.20 mA'));
	assert(j.includes('-23.01 dBm (5 µW)'), 'optical uW must render dBm + µW');
	assert(j.includes('1850 RPM'), 'fan RPM must render cleanly');
	assert(j.includes('Uncalibrated') && j.includes('Raw'), 'raw RF meter must be tagged Uncalibrated');
	assert(j.includes('in-memory only'), 'hero meta must indicate in-memory session buffer');
	assert(!j.includes('RAM Buffer'), 'must not display removed daemon RAM Buffer');
	assert(!j.includes('Export JSON') && !j.includes('Export CSV') && !j.includes('Reset Min/Max/Avg'), 'must remove export/reset buttons');
	assert(j.includes('PON Safety, FEC & PBO') && j.includes('FEC Corrected'), 'PON card must show when extra.pon present');
	assert(j.includes('12.4 %') && j.includes('0.21 / 0.18 / 0.15') && j.includes('pon0'), 'top-level sys/load/net must render cleanly');

	// Trigger two live polls so session min/max/avg and gap/flatline/polyline SVGs render
	await dash.sandbox._pollFn();
	await dash.sandbox._pollFn();
	const polled = JSON.stringify(tree);
	assertClean(polled, 'HG323DAC polled SVGs');
	assert(polled.includes('60.50 °C') && polled.includes('61.50 °C') && polled.includes('62.50 °C'),
		'ephemeral session stats must track min (60.50), avg (61.50), and max (62.50)');
	assert(rpcMethods.every((m) => m === 'status'), 'only status RPC method may be invoked');

	const tags = [];
	collectTags(tree, tags);
	const svgs = tags.filter((t) => t.tag === 'svg');
	assert(svgs.length >= 3, 'must render inline SVG charts from in-memory session points');
	const polys = tags.filter((t) => t.tag === 'polyline');
	assert(polys.length >= 2, 'multi-point sensors must emit polylines');
	const dashLines = tags.filter((t) => t.tag === 'line' && t.attrs['stroke-dasharray']);
	assert(dashLines.length >= 1, 'thresholds must render dashed SVG reference lines');

	// Fresh render must reset in-memory session state (ephemeral, wiped on reload)
	const freshDash = loadLuciModule(dashPath, () => hg323Status);
	const freshTree = freshDash.mod.render(await freshDash.mod.load());
	const freshJson = JSON.stringify(freshTree);
	assert(freshJson.includes('Session samples: 1'), 'fresh view load must start with 1 ephemeral sample');
	assert(!freshJson.includes('60.50 °C'), 'fresh view load must not retain previous session min');

	// 2. Generic non-PON OpenWrt router fixture
	const genericStatus = {
		sensors: [{ id: 'thermal_zone0', label: 'cpu-thermal', chip: 'cpu-thermal', group: 'thermal', source: 'thermal_zone0/temp', kind: 'temp', unit: '°C', calibrated: true, value: 48.5, limit_max: 75, limit_crit: 95, status: 'ok' }],
		sys: { uptime_s: 600, cpu_pct: 3.1, load: [0.05, 0.04, 0.02], mem_total_kb: 262144, mem_avail_kb: 196608 },
		net: [],
		extra: { pon: null }
	};
	const gDash = loadLuciModule(dashPath, () => genericStatus);
	const gJson = JSON.stringify(gDash.mod.render(await gDash.mod.load()));
	assertClean(gJson, 'generic');
	assert(!gJson.includes('PON Safety, FEC & PBO'), 'must hide PON card cleanly when extra.pon is null');
	assert(gJson.includes('48.50 °C'));

	// 3. Uninitialized DDM + Empty/no-sensors
	const uninitStatus = {
		sensors: [
			{ id: 'gn_t', label: 'GN25L95 Temp', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, value: null, status: 'uninit' },
			{ id: 'unk', label: 'Stub', chip: 'stub', group: 'hwmon', source: 'hwmon9/temp1_input', kind: 'temp', unit: '°C', value: null, status: 'unsupported' }
		],
		extra: { pon: null }
	};
	const uDash = loadLuciModule(dashPath, () => uninitStatus);
	const uJson = JSON.stringify(uDash.mod.render(await uDash.mod.load()));
	assertClean(uJson, 'uninit');
	assert(uJson.includes('DDM Uninit') && uJson.includes('Unsupported'));

	const emptyDash = loadLuciModule(dashPath, () => ({ error: 'tempd_unavailable', sensors: [] }));
	const eJson = JSON.stringify(emptyDash.mod.render(await emptyDash.mod.load()));
	assertClean(eJson, 'empty');
	assert(eJson.includes('No sensors discovered') && eJson.includes('tempd daemon unavailable'));

	// 4. Adversarial NaN / Infinity / null / bad strings / negative °C (-5.25°C)
	const advStatus = {
		sensors: [
			{ id: 'neg', label: 'Cold Probe', chip: 'lm75', group: 'hwmon', source: 'hwmon2/temp1_input', kind: 'temp', unit: '°C', calibrated: true, value: -5.25, limit_min: -20, limit_max: 50, limit_crit: 70, status: 'ok' },
			{ id: 'bad', label: 'Bad Probe', chip: 'bad', group: 'hwmon', source: 'hwmon3/temp1_input', kind: 'temp', unit: '°C', calibrated: true, value: NaN, limit_max: Infinity, status: 'error' },
			{ id: 'nil', label: 'Null Probe', chip: 'nil', group: 'hwmon', source: 'hwmon4/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, value: null, status: 'error' }
		],
		sys: { uptime_s: NaN, cpu_pct: Infinity, load: ['bad', null], mem_total_kb: -1 },
		extra: { pon: null }
	};
	const aDash = loadLuciModule(dashPath, () => advStatus);
	const aTree = aDash.mod.render(await aDash.mod.load());
	await aDash.sandbox._pollFn();
	const aJson = JSON.stringify(aTree);
	assertClean(aJson, 'adversarial');
	assert(aJson.includes('-5.25 °C'), 'negative °C -5.25 °C must render verbatim');
	assert(aJson.includes('Error'), 'error sensor badge must render');

	// 5. config.js options: enabled, verbose_log, warn_temp_c, crit_temp_c (no history/flash/interval)
	const cfg = loadLuciModule(cfgPath, () => ({}));
	await cfg.mod.load();
	const cfgTree = cfg.mod.render();
	const optNames = cfgTree.children[0].options.map((o) => o.name);
	for (const req of ['enabled', 'verbose_log', 'warn_temp_c', 'crit_temp_c'])
		assert(optNames.includes(req), `config.js missing option ${req}`);
	for (const removed of ['interval_sec', 'history_samples', 'flash_persist', '_ram_preview'])
		assert(!optNames.includes(removed), `config.js must remove option ${removed}`);
	const verboseOpt = cfgTree.children[0].options.find((o) => o.name === 'verbose_log');
	assert.strictEqual(verboseOpt.default, '1', 'verbose_log must default to 1');
	assert(/logread/i.test(verboseOpt.label), 'verbose_log label must mention logread');

	// 6. include/26_temp.js overview widget (live-only: Sensor, Live, Status)
	const inc = loadLuciModule(incPath, () => hg323Status);
	const incTree = inc.mod.render(await inc.mod.load());
	assert.strictEqual(incTree.tag, 'table');
	const incJson = JSON.stringify(incTree);
	assertClean(incJson, '26_temp HG323DAC');
	assert(incJson.includes('62.50 °C') && incJson.includes('Uncalibrated'));
	assert(!incJson.includes('"Min"') && !incJson.includes('"Max"'), '26_temp must be live-only without Min/Max columns');
	assert(!incJson.includes('1850 RPM'), '26_temp overview should focus on temp sensors');

	const advInc = loadLuciModule(incPath, () => advStatus);
	const advIncJson = JSON.stringify(advInc.mod.render(await advInc.mod.load()));
	assertClean(advIncJson, '26_temp adversarial');
	assert(advIncJson.includes('-5.25 °C'));

	const emptyInc = loadLuciModule(incPath, () => ({ sensors: [] }));
	assert(JSON.stringify(emptyInc.mod.render(await emptyInc.mod.load())).includes('No temperature sensors available'));

	console.log('  [PASS] luci-app-temp live-only dashboard, config, 26_temp, SVGs & storage checks passed');
})().catch((e) => {
	console.error(e);
	process.exit(1);
});
