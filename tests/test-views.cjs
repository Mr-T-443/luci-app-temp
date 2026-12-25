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
		Promise, Date, Math, Number, String, Array, Object, JSON, isNaN,
		URL: { createObjectURL: () => 'blob:mock', revokeObjectURL: () => {} },
		Blob: function() {}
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

const hg323Status = {
	schema: 1,
	ts: 1700000015,
	interval_sec: 5,
	history_samples: 720,
	ram_bytes: 24576,
	uptime_s: 3665,
	load: [0.21, 0.18, 0.15],
	cpu_pct: 12.4,
	mem: { total_kb: 131072, avail_kb: 81920, free_kb: 65536, cached_kb: 12288, buffers_kb: 4096 },
	sensors: [
		{ id: 'soc_temp', label: 'RTL9607C SoC Die', chip: 'realtek-thermal', group: 'thermal', source: 'thermal_zone0/temp', kind: 'temp', unit: 'mC', calibrated: true, raw: false, value: 62500, min: 48000, max: 67250, avg: 58100, samples: 120, limit_min: 0, limit_max: 85000, limit_crit: 105000, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_temp', label: 'GN25L95 Temp', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, raw: false, value: 44100, min: 35000, max: 46500, avg: 41200, samples: 120, limit_min: null, limit_max: 70000, limit_crit: 85000, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_vcc', label: 'GN25L95 Supply', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/in0_input', kind: 'volt', unit: 'mV', calibrated: true, raw: false, value: 3290, min: 3250, max: 3320, avg: 3285, samples: 120, limit_min: 3000, limit_max: 3600, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_bias', label: 'GN25L95 Bias', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/curr1_input', kind: 'curr', unit: 'mA', calibrated: true, raw: false, value: 11.2, min: 10.0, max: 13.5, avg: 11.1, samples: 120, limit_min: null, limit_max: 90, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'bosa_rx', label: 'GN25L95 RX Power', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/power2_input', kind: 'power', unit: 'uW', calibrated: true, raw: false, value: 5, min: 4, max: 8, avg: 5, samples: 120, limit_min: 1, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'wifi_2g_raw', label: 'RTL8192FE RF Meter', chip: 'rtl8192fe', group: 'debugfs', source: 'rtl8192fe/phy0/therm', kind: 'raw_therm', unit: 'raw', calibrated: false, raw: true, value: 37, min: 34, max: 39, avg: 36, samples: 120, limit_min: null, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' },
		{ id: 'case_fan', label: 'Chassis Fan', chip: 'gpio-fan', group: 'hwmon', source: 'hwmon1/fan1_input', kind: 'fan', unit: 'RPM', calibrated: true, raw: false, value: 1850, min: 1200, max: 2100, avg: 1700, samples: 120, limit_min: null, limit_max: null, limit_crit: null, limit_lcrit: null, status: 'ok' }
	],
	net: [{ iface: 'pon0', carrier: 1, rx_bytes: 1048576, tx_bytes: 524288, rx_err: 0, tx_err: 0, rx_drop: 1, tx_drop: 0 }],
	extra: { pon_safety: null, pon: { tx_safety: { tripped: 0, reason: 'ok', trips: 0, max_temp_c: 85, max_bias_ma: 90, pulse_timeout_ms: 500, temp_ok: 1, temp_mc: 44100, bias_ok: 1, bias_ma: 11 }, fec_corr: 42, fec_uncorr: 0, crc8: 0, pbo_cnt: 3 } }
};

function assertClean(json, ctx) {
	assert(!json.includes('NaN'), `${ctx}: must not contain NaN`);
	assert(!json.includes('Infinity'), `${ctx}: must not contain Infinity`);
}

(async () => {
	// 1. HG323DAC full fixture + SVG gap / flatline / single-point checks
	const histById = {
		soc_temp: { points: [[1700000000, 60000], [1700000005, null], [1700000010, 62500], [1700000015, 63000]] },
		bosa_temp: { points: [[1700000000, 44100], [1700000005, 44100], [1700000010, 44100]] },
		wifi_2g_raw: { points: [[1700000000, 37]] }
	};
	const dash = loadLuciModule(dashPath, (spec, args) => {
		if (spec.method === 'status') return hg323Status;
		if (spec.method === 'history') return histById[args[0]] || { points: [] };
		return { ok: true };
	});
	const tree = dash.mod.render(await dash.mod.load());
	const j = JSON.stringify(tree);
	assertClean(j, 'HG323DAC initial');
	assert(j.includes('62.50 °C') && j.includes('3.290 V') && j.includes('11.20 mA'));
	assert(j.includes('-23.01 dBm (5 µW)'), 'optical uW must render dBm + µW');
	assert(j.includes('1850 RPM'), 'fan RPM must render cleanly');
	assert(j.includes('Uncalibrated') && j.includes('Raw'), 'raw RF meter must be tagged Uncalibrated');
	assert(j.includes('24.00 KiB'), 'RAM buffer indicator must show ram_bytes');
	assert(j.includes('PON Safety, FEC & PBO') && j.includes('FEC Corrected'), 'PON card must show when extra.pon present');
	assert(j.includes('12.4 %') && j.includes('0.21 / 0.18 / 0.15') && j.includes('pon0'), 'top-level sys/load/net must render cleanly');

	// Trigger live poll so history SVGs render
	await dash.sandbox._pollFn();
	const polled = JSON.stringify(tree);
	assertClean(polled, 'HG323DAC polled SVGs');
	const tags = [];
	collectTags(tree, tags);
	const svgs = tags.filter((t) => t.tag === 'svg');
	assert(svgs.length >= 3, 'must render inline SVG charts for gap, flatline, and single-point sensors');
	const polys = tags.filter((t) => t.tag === 'polyline');
	assert(polys.length >= 2, 'gap and flatline sensors must emit polylines');
	const circles = tags.filter((t) => t.tag === 'circle');
	assert(circles.length >= 1, 'single-point sensor must emit circle marker without NaN');
	const dashLines = tags.filter((t) => t.tag === 'line' && t.attrs['stroke-dasharray']);
	assert(dashLines.length >= 1, 'thresholds must render dashed SVG reference lines');

	// 2. Generic non-PON OpenWrt router fixture
	const genericStatus = {
		ram_bytes: 4096,
		sensors: [{ id: 'thermal_zone0', label: 'cpu-thermal', chip: 'cpu-thermal', group: 'thermal', source: 'thermal_zone0/temp', kind: 'temp', unit: '°C', calibrated: true, value: 48.5, min: 40, max: 52, avg: 46, count: 10, thresholds: { max: 75, crit: 95 }, status: 'ok' }],
		sys: { uptime_s: 600, cpu_pct: 3.1, load: [0.05, 0.04, 0.02], mem_total_kb: 262144, mem_avail_kb: 196608 },
		net: [],
		extra: { pon: null }
	};
	const gDash = loadLuciModule(dashPath, () => genericStatus);
	const gJson = JSON.stringify(gDash.mod.render(await gDash.mod.load()));
	assertClean(gJson, 'generic');
	assert(!gJson.includes('PON Safety, FEC & PBO'), 'must hide PON card cleanly when extra.pon is null');
	assert(gJson.includes('48.50 °C') && gJson.includes('4.00 KiB'));

	// 3. Uninitialized DDM + Empty/no-sensors
	const uninitStatus = {
		ram_bytes: 0,
		sensors: [
			{ id: 'gn_t', label: 'GN25L95 Temp', chip: 'gn25l95', group: 'hwmon', source: 'hwmon0/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, value: null, min: null, max: null, avg: null, count: 0, thresholds: {}, status: 'ddm_uninit' },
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
		ram_bytes: NaN,
		sensors: [
			{ id: 'neg', label: 'Cold Probe', chip: 'lm75', group: 'hwmon', source: 'hwmon2/temp1_input', kind: 'temp', unit: '°C', calibrated: true, value: -5.25, min: -10.5, max: -1.0, avg: -4.2, count: 5, thresholds: { min: -20, max: 50, crit: 70 }, status: 'ok' },
			{ id: 'bad', label: 'Bad Probe', chip: 'bad', group: 'hwmon', source: 'hwmon3/temp1_input', kind: 'temp', unit: '°C', calibrated: true, value: NaN, min: Infinity, max: -Infinity, avg: 'oops', count: 'bad', thresholds: { max: Infinity }, status: 'error' },
			{ id: 'nil', label: 'Null Probe', chip: 'nil', group: 'hwmon', source: 'hwmon4/temp1_input', kind: 'temp', unit: 'mC', calibrated: true, value: null, min: '', max: undefined, avg: null, count: null, thresholds: {}, status: 'error' }
		],
		sys: { uptime_s: NaN, cpu_pct: Infinity, load: ['bad', null], mem_total_kb: -1 },
		extra: { pon: null }
	};
	const aDash = loadLuciModule(dashPath, (spec) => {
		if (spec.method === 'status') return advStatus;
		return { points: [[1700000000, -5.25], [1700000005, NaN], [1700000010, Infinity], [1700000015, null], [1700000020, -6.0]] };
	});
	const aTree = aDash.mod.render(await aDash.mod.load());
	await aDash.sandbox._pollFn();
	const aJson = JSON.stringify(aTree);
	assertClean(aJson, 'adversarial');
	assert(aJson.includes('-5.25 °C'), 'negative °C -5.25 °C must render verbatim');
	assert(aJson.includes('Error'), 'error sensor badge must render');

	// 5. config.js options, flash-wear warning, and RAM preview
	const cfg = loadLuciModule(cfgPath, () => ({}), (s, sec, opt) => (opt === 'history_samples' ? '720' : (opt === 'interval_sec' ? '5' : '0')));
	await cfg.mod.load();
	const cfgTree = cfg.mod.render();
	const optNames = cfgTree.children[0].options.map((o) => o.name);
	for (const req of ['enabled', 'interval_sec', 'history_samples', 'warn_temp_c', 'crit_temp_c', 'flash_persist', '_ram_preview'])
		assert(optNames.includes(req), `config.js missing option ${req}`);
	const flashOpt = cfgTree.children[0].options.find((o) => o.name === 'flash_persist');
	assert(flashOpt.default === '0' && /flash wear/i.test(flashOpt.desc), 'flash_persist must default to 0 with flash-wear warning');
	const ramPreview = cfgTree.children[0].options.find((o) => o.name === '_ram_preview').cfgvalue('main');
	assert(ramPreview.includes('KiB') && ramPreview.includes('720 samples'), 'RAM budget preview must compute buffer estimate');

	// 6. include/26_temp.js overview widget
	const inc = loadLuciModule(incPath, () => hg323Status);
	const incTree = inc.mod.render(await inc.mod.load());
	assert.strictEqual(incTree.tag, 'table');
	const incJson = JSON.stringify(incTree);
	assertClean(incJson, '26_temp HG323DAC');
	assert(incJson.includes('62.50 °C') && incJson.includes('Uncalibrated'));
	assert(!incJson.includes('1850 RPM'), '26_temp overview should focus on temp sensors');

	const advInc = loadLuciModule(incPath, () => advStatus);
	const advIncJson = JSON.stringify(advInc.mod.render(await advInc.mod.load()));
	assertClean(advIncJson, '26_temp adversarial');
	assert(advIncJson.includes('-5.25 °C'));

	const emptyInc = loadLuciModule(incPath, () => ({ sensors: [] }));
	assert(JSON.stringify(emptyInc.mod.render(await emptyInc.mod.load())).includes('No temperature sensors available'));

	console.log('  [PASS] luci-app-temp dashboard, config, 26_temp, SVGs & adversarial fixtures passed');
})().catch((e) => {
	console.error(e);
	process.exit(1);
});
