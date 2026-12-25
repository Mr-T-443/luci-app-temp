/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';
'require view';
'require dom';
'require rpc';
'require poll';
'require uci';

var callStatus = rpc.declare({ object: 'luci.temp', method: 'status', expect: {} });
var callHistory = rpc.declare({ object: 'luci.temp', method: 'history', params: ['id', 'limit'], expect: {} });
var callExport = rpc.declare({ object: 'luci.temp', method: 'export', params: ['fmt'], expect: {} });
var callResetStats = rpc.declare({ object: 'luci.temp', method: 'reset_stats', expect: {} });

var HIST_LIMIT = 300;
var SVG_W = 460;
var SVG_H = 140;
var SVG_PAD_X = 6;
var SVG_PAD_Y = 8;

var STATUS_META = {
	ok: { label: 'OK', cls: 'ok' },
	warn: { label: 'Warn', cls: 'warn' },
	crit: { label: 'Crit', cls: 'crit' },
	ddm_uninit: { label: 'DDM Uninit', cls: 'ddm_uninit' },
	uninit: { label: 'DDM Uninit', cls: 'ddm_uninit' },
	raw: { label: 'Raw', cls: 'raw' },
	error: { label: 'Error', cls: 'error' },
	unsupported: { label: 'Unsupported', cls: 'unsupported' }
};

var UNIT_SPECS = {
	mc: { unit: '°C', scale: 0.001, dec: 2 },
	'°c': { unit: '°C', scale: 1, dec: 2 },
	c: { unit: '°C', scale: 1, dec: 2 },
	degc: { unit: '°C', scale: 1, dec: 2 },
	mv: { unit: 'V', scale: 0.001, dec: 3 },
	v: { unit: 'V', scale: 1, dec: 3 },
	ma: { unit: 'mA', scale: 1, dec: 2 },
	uw: { unit: 'µW', scale: 1, dec: 0, optical: true },
	'µw': { unit: 'µW', scale: 1, dec: 0, optical: true },
	dbm: { unit: 'dBm', scale: 1, dec: 2 },
	rpm: { unit: 'RPM', scale: 1, dec: 0 },
	raw: { unit: 'raw', scale: 1, dec: 0, raw: true },
	count: { unit: '', scale: 1, dec: 0 }
};

function loadStylesheet() {
	if (document.getElementById('temp-view-css'))
		return;
	var ver = (L.env && L.env.resource_version) ? ('?v=' + L.env.resource_version) : '';
	var head = document.querySelector('head');
	if (!head)
		return;
	head.appendChild(E('link', {
		id: 'temp-view-css',
		rel: 'stylesheet',
		type: 'text/css',
		href: L.resource('view/status/temp/temp.css') + ver
	}));
}

function prop(obj, key, def) {
	return (obj && obj[key] != null) ? obj[key] : def;
}

function toFiniteNum(v) {
	if (typeof v === 'number')
		return Number.isFinite(v) ? v : null;
	if (typeof v === 'string' && v.trim() !== '') {
		var n = Number(v);
		return Number.isFinite(n) ? n : null;
	}
	return null;
}

function toNonNegNum(v) {
	var n = toFiniteNum(v);
	return (n != null && n >= 0) ? n : null;
}

function isRawSensor(s) {
	var u = String(prop(s, 'unit', '')).toLowerCase();
	var k = String(prop(s, 'kind', '')).toLowerCase();
	return !!s.raw || s.calibrated === false || u === 'raw' || k === 'raw_therm';
}

function getUnitSpec(s) {
	var rawU = String(prop(s, 'unit', '')).trim();
	var key = rawU.toLowerCase();
	if (UNIT_SPECS[key])
		return UNIT_SPECS[key];
	if (isRawSensor(s))
		return UNIT_SPECS.raw;
	return { unit: rawU, scale: 1, dec: 2 };
}

function scaleVal(v, spec) {
	var n = toFiniteNum(v);
	if (n == null)
		return null;
	var out = n * spec.scale;
	return Number.isFinite(out) ? out : null;
}

function uwToDbm(uw) {
	var n = toNonNegNum(uw);
	if (n == null || n <= 0)
		return null;
	var dbm = 10 * Math.log(n / 1000) / Math.LN10;
	return Number.isFinite(dbm) ? dbm : null;
}

function fmtOptical(val, isPrimary) {
	var uw = toNonNegNum(val);
	if (uw == null)
		return '—';
	var dbm = uwToDbm(uw);
	var uwTxt = Math.round(uw) + ' µW';
	if (dbm == null)
		return isPrimary ? ('— dBm (' + uwTxt + ')') : uwTxt;
	return dbm.toFixed(2) + ' dBm (' + uwTxt + ')';
}

function fmtScaled(raw, spec, isPrimary) {
	var n = scaleVal(raw, spec);
	if (n == null)
		return '—';
	if (spec.optical)
		return fmtOptical(n, isPrimary);
	var numTxt = n.toFixed(spec.dec);
	return spec.unit ? (numTxt + ' ' + spec.unit) : numTxt;
}

function fmtBytes(b) {
	var n = toNonNegNum(b);
	if (n == null)
		return '—';
	var units = ['B', 'KiB', 'MiB', 'GiB', 'TiB'];
	var i = 0;
	while (n >= 1024 && i < units.length - 1) {
		n /= 1024;
		i++;
	}
	return n.toFixed(i === 0 ? 0 : 2) + ' ' + units[i];
}

function fmtUptime(s) {
	var n = toNonNegNum(s);
	if (n == null)
		return '—';
	var d = Math.floor(n / 86400);
	var h = Math.floor((n % 86400) / 3600);
	var m = Math.floor((n % 3600) / 60);
	var sec = Math.floor(n % 60);
	var out = [];
	if (d > 0) out.push(d + 'd');
	if (h > 0 || d > 0) out.push(h + 'h');
	out.push(m + 'm ' + sec + 's');
	return out.join(' ');
}

function fmtTs(ts) {
	var n = toNonNegNum(ts);
	if (n == null || n < 1000000)
		return '';
	var ms = n > 10000000000 ? n : (n * 1000);
	return new Date(ms).toLocaleTimeString();
}

function statusInfo(s) {
	var raw = String(prop(s, 'status', 'ok')).toLowerCase();
	if (raw === 'ok' && isRawSensor(s))
		return STATUS_META.raw;
	return STATUS_META[raw] || STATUS_META.unsupported;
}

function badge(text, cls) {
	return E('span', { class: 'temp-badge temp-badge-' + (cls || 'unsupported') }, text);
}

function statusBadge(s) {
	var info = statusInfo(s);
	return badge(info.label, info.cls);
}

function sensorGroupLabel(s) {
	var g = String(prop(s, 'group', '') || '').trim();
	return g ? g.toUpperCase() : '—';
}

function getThresholds(s) {
	var th = prop(s, 'thresholds', prop(s, 'limits', null));
	if (th && typeof th === 'object')
		return th;
	return {
		min: prop(s, 'limit_min', null),
		max: prop(s, 'limit_max', null),
		crit: prop(s, 'limit_crit', null)
	};
}

function getSampleCount(s) {
	var c = toNonNegNum(prop(s, 'samples', prop(s, 'count', prop(s, 'valid_count', null))));
	return (c != null) ? String(Math.floor(c)) : '—';
}

function fmtThresholds(s, spec) {
	var th = getThresholds(s);
	var parts = [];
	var mn = scaleVal(th.min, spec);
	var mx = scaleVal(th.max, spec);
	var cr = scaleVal(th.crit, spec);
	if (mn != null) parts.push('Min ' + mn.toFixed(spec.dec));
	if (mx != null) parts.push('Max ' + mx.toFixed(spec.dec));
	if (cr != null) parts.push('Crit ' + cr.toFixed(spec.dec));
	return parts.length ? (parts.join(' / ') + (spec.unit ? (' ' + spec.unit) : '')) : '—';
}

function svgEl(tag, attrs, children) {
	var el = document.createElementNS('http://www.w3.org/2000/svg', tag);
	Object.keys(attrs || {}).forEach(function(k) { el.setAttribute(k, String(attrs[k])); });
	(children || []).forEach(function(c) { el.appendChild(c); });
	return el;
}

function chartColor(s) {
	var cls = statusInfo(s).cls;
	if (cls === 'crit' || cls === 'error') return '#dc2626';
	if (cls === 'warn' || cls === 'ddm_uninit') return '#d97706';
	if (cls === 'raw') return '#0284c7';
	return '#00ac59';
}

function normalizeHistPoints(raw, spec) {
	var list = [];
	if (Array.isArray(raw))
		list = raw;
	else if (raw && Array.isArray(raw.samples))
		list = raw.samples;
	else if (raw && Array.isArray(raw.points))
		list = raw.points;

	return list.map(function(pt) {
		if (Array.isArray(pt))
			return { ts: toFiniteNum(pt[0]), val: scaleVal(pt[1], spec) };
		if (pt && typeof pt === 'object')
			return { ts: toFiniteNum(pt.ts), val: scaleVal(prop(pt, 'value', pt.val), spec) };
		return { ts: null, val: scaleVal(pt, spec) };
	});
}

function computeAxisBounds(vals, threshList) {
	var mn = Math.min.apply(null, vals);
	var mx = Math.max.apply(null, vals);
	threshList.forEach(function(t) {
		if (t.v != null && Number.isFinite(t.v)) {
			if (Math.abs(t.v - mn) <= Math.max(40, (mx - mn) * 2 + 10)) {
				mn = Math.min(mn, t.v);
				mx = Math.max(mx, t.v);
			}
		}
	});
	var span = mx - mn;
	if (!Number.isFinite(span) || span < 0.001) {
		mn -= 1;
		mx += 1;
	} else {
		mn -= span * 0.08;
		mx += span * 0.08;
	}
	return { min: mn, max: mx };
}

function pointX(idx, len) {
	var usable = SVG_W - SVG_PAD_X * 2;
	if (len <= 1)
		return SVG_W / 2;
	return SVG_PAD_X + (idx / (len - 1)) * usable;
}

function pointY(val, bounds) {
	var usable = SVG_H - SVG_PAD_Y * 2;
	var denom = bounds.max - bounds.min;
	if (!Number.isFinite(denom) || denom <= 0)
		return SVG_H / 2;
	var ratio = (val - bounds.min) / denom;
	return SVG_H - SVG_PAD_Y - ratio * usable;
}

function splitSegments(pts, bounds) {
	var segs = [];
	var cur = [];
	var singles = [];
	for (var i = 0; i < pts.length; i++) {
		var p = pts[i];
		if (p.val == null) {
			if (cur.length === 1) singles.push(cur[0]);
			else if (cur.length > 1) segs.push(cur);
			cur = [];
			continue;
		}
		cur.push({ x: pointX(i, pts.length), y: pointY(p.val, bounds), v: p.val, ts: p.ts });
	}
	if (cur.length === 1) singles.push(cur[0]);
	else if (cur.length > 1) segs.push(cur);
	return { segs: segs, singles: singles };
}

function addThresholdLines(svg, threshList, bounds, spec) {
	threshList.forEach(function(t) {
		if (t.v == null || t.v < bounds.min || t.v > bounds.max)
			return;
		var y = pointY(t.v, bounds).toFixed(1);
		var tip = t.label + ': ' + t.v.toFixed(spec.dec) + (spec.unit ? (' ' + spec.unit) : '');
		svg.appendChild(svgEl('line', {
			x1: SVG_PAD_X, y1: y, x2: SVG_W - SVG_PAD_X, y2: y,
			stroke: t.color, 'stroke-width': '1.2', 'stroke-dasharray': '4 4'
		}, [svgEl('title', {}, [{ nodeValue: tip }])]));
	});
}

function addGridLines(svg) {
	[0.25, 0.5, 0.75].forEach(function(f) {
		var gy = (SVG_PAD_Y + (SVG_H - SVG_PAD_Y * 2) * f).toFixed(1);
		svg.appendChild(svgEl('line', {
			x1: SVG_PAD_X, y1: gy, x2: SVG_W - SVG_PAD_X, y2: gy,
			stroke: 'rgba(128,128,128,0.2)', 'stroke-width': '1'
		}));
	});
}

function appendTooltipDots(svg, pts, bounds, color, spec) {
	var step = Math.max(1, Math.ceil(pts.length / 40));
	for (var i = 0; i < pts.length; i += step) {
		var p = pts[i];
		if (p.val == null)
			continue;
		var tsStr = fmtTs(p.ts);
		var tip = (tsStr ? (tsStr + ' — ') : '') + p.val.toFixed(spec.dec) + (spec.unit ? (' ' + spec.unit) : '');
		svg.appendChild(svgEl('circle', {
			cx: pointX(i, pts.length).toFixed(1),
			cy: pointY(p.val, bounds).toFixed(1),
			r: '2.5',
			fill: color,
			'fill-opacity': '0.85'
		}, [svgEl('title', {}, [{ nodeValue: tip }])]));
	}
}

function buildChartSvg(s, pts, spec) {
	var valid = [];
	pts.forEach(function(p) {
		if (p.val != null && Number.isFinite(p.val))
			valid.push(p.val);
	});
	if (valid.length === 0)
		return null;

	var th = getThresholds(s);
	var threshList = [
		{ label: 'Min', v: scaleVal(th.min, spec), color: '#0284c7' },
		{ label: 'Max', v: scaleVal(th.max, spec), color: '#d97706' },
		{ label: 'Crit', v: scaleVal(th.crit, spec), color: '#dc2626' }
	];
	var bounds = computeAxisBounds(valid, threshList);
	var color = chartColor(s);
	var svg = svgEl('svg', {
		viewBox: '0 0 ' + SVG_W + ' ' + SVG_H,
		class: 'temp-svg',
		role: 'img',
		'aria-label': prop(s, 'label', prop(s, 'id', 'sensor')) + ' history chart',
		preserveAspectRatio: 'none'
	});
	svg.appendChild(svgEl('title', {}, [{ nodeValue: prop(s, 'label', 'Sensor') + ' (' + valid.length + ' pts)' }]));
	addGridLines(svg);
	addThresholdLines(svg, threshList, bounds, spec);

	var split = splitSegments(pts, bounds);
	split.segs.forEach(function(seg) {
		var pstr = seg.map(function(pt) { return pt.x.toFixed(1) + ',' + pt.y.toFixed(1); }).join(' ');
		svg.appendChild(svgEl('polyline', {
			points: pstr, fill: 'none', stroke: color,
			'stroke-width': '2', 'vector-effect': 'non-scaling-stroke'
		}));
	});
	split.singles.forEach(function(pt) {
		var tip = pt.v.toFixed(spec.dec) + (spec.unit ? (' ' + spec.unit) : '');
		svg.appendChild(svgEl('circle', {
			cx: pt.x.toFixed(1), cy: pt.y.toFixed(1), r: '3.5', fill: color
		}, [svgEl('title', {}, [{ nodeValue: tip }])]));
	});
	if (valid.length > 1)
		appendTooltipDots(svg, pts, bounds, color, spec);

	return { svg: svg, min: bounds.min, max: bounds.max, count: valid.length };
}

function renderSensorCard(s) {
	var spec = getUnitSpec(s);
	var rawTag = isRawSensor(s) ? E('span', { class: 'temp-uncal-tag' }, 'Uncalibrated') : '';
	return E('div', { class: 'kpi temp-kpi-card' }, [
		E('div', { class: 'temp-kpi-head' }, [
			E('div', {}, [
				E('div', { class: 'temp-kpi-title' }, prop(s, 'label', prop(s, 'id', 'Sensor'))),
				E('div', { class: 'temp-kpi-sub' }, prop(s, 'chip', '—') + ' • ' + sensorGroupLabel(s))
			]),
			statusBadge(s)
		]),
		E('div', { class: 'temp-kpi-val' }, [fmtScaled(s.value, spec, true), rawTag]),
		E('div', { class: 'temp-kpi-stats' }, [
			E('span', {}, 'Min ' + fmtScaled(s.min, spec, false)),
			E('span', {}, 'Avg ' + fmtScaled(s.avg, spec, false)),
			E('span', {}, 'Max ' + fmtScaled(s.max, spec, false))
		])
	]);
}

function renderSensorRow(s) {
	var spec = getUnitSpec(s);
	var valKids = [fmtScaled(s.value, spec, true)];
	if (isRawSensor(s))
		valKids.push(E('span', { class: 'temp-uncal-tag' }, 'Uncalibrated'));
	return E('tr', { class: 'tr' }, [
		E('td', { class: 'td' }, prop(s, 'label', prop(s, 'id', '—'))),
		E('td', { class: 'td temp-mono' }, prop(s, 'chip', '—')),
		E('td', { class: 'td' }, sensorGroupLabel(s)),
		E('td', { class: 'td temp-mono' }, prop(s, 'source', '—')),
		E('td', { class: 'td' }, valKids),
		E('td', { class: 'td' }, fmtScaled(s.min, spec, false)),
		E('td', { class: 'td' }, fmtScaled(s.max, spec, false)),
		E('td', { class: 'td' }, fmtScaled(s.avg, spec, false)),
		E('td', { class: 'td' }, getSampleCount(s)),
		E('td', { class: 'td' }, fmtThresholds(s, spec)),
		E('td', { class: 'td' }, statusBadge(s))
	]);
}

function renderSensorsSection(sensors) {
	if (!sensors.length) {
		return E('div', { class: 'cbi-section' }, [
			E('h3', {}, 'Discovered Sensors'),
			E('div', { class: 'temp-banner' }, 'No sensors discovered on this device.')
		]);
	}
	var hdr = E('tr', { class: 'tr table-titles' }, [
		'Label', 'Chip', 'Group', 'Source', 'Live', 'Min', 'Max', 'Avg', 'Samples', 'Thresholds', 'Status'
	].map(function(h) { return E('th', { class: 'th' }, h); }));
	return E('div', { class: 'temp-root' }, [
		E('div', { class: 'temp-kpi-grid' }, sensors.map(renderSensorCard)),
		E('div', { class: 'cbi-section' }, [
			E('h3', {}, 'All Sensors'),
			E('div', { class: 'temp-table-wrap' }, [
				E('table', { class: 'table' }, [hdr].concat(sensors.map(renderSensorRow)))
			])
		])
	]);
}

function renderChartCard(s, histMap) {
	var spec = getUnitSpec(s);
	var pts = normalizeHistPoints(histMap[s.id], spec);
	var built = buildChartSvg(s, pts, spec);
	var body = built ? E('div', { class: 'temp-chart-body' }, [
		E('div', { class: 'temp-chart-axis' }, [
			E('span', {}, built.max.toFixed(spec.dec)),
			E('span', {}, ((built.min + built.max) / 2).toFixed(spec.dec)),
			E('span', {}, built.min.toFixed(spec.dec))
		]),
		E('div', { class: 'temp-chart-canvas' }, [built.svg])
	]) : E('div', { class: 'temp-chart-empty' }, 'No valid history samples yet.');
	var titleKids = [prop(s, 'label', prop(s, 'id', 'Sensor'))];
	if (isRawSensor(s))
		titleKids.push(E('span', { class: 'temp-uncal-tag' }, 'Uncalibrated'));
	return E('div', { class: 'temp-chart-card' }, [
		E('div', { class: 'temp-chart-head' }, [
			E('div', { class: 'temp-chart-title' }, titleKids),
			statusBadge(s)
		]),
		body,
		E('div', { class: 'temp-chart-foot' }, [
			E('span', {}, 'Min: ' + fmtScaled(s.min, spec, false)),
			E('span', {}, 'Avg: ' + fmtScaled(s.avg, spec, false)),
			E('span', {}, 'Max: ' + fmtScaled(s.max, spec, false)),
			E('span', {}, 'Samples: ' + (built ? String(built.count) : '0'))
		])
	]);
}

function renderChartsSection(sensors, histMap) {
	if (!sensors.length)
		return E('div', {});
	return E('div', { class: 'cbi-section' }, [
		E('h3', {}, 'Historical Trends'),
		E('div', { class: 'temp-charts-grid' }, sensors.map(function(s) {
			return renderChartCard(s, histMap);
		}))
	]);
}

function kvRow(k, v) {
	return E('tr', {}, [
		E('td', { class: 'temp-k' }, k),
		E('td', { class: 'temp-v' }, v)
	]);
}

function fmtLoadAvg(ld) {
	if (!Array.isArray(ld) || !ld.length)
		return '—';
	var parts = ld.map(function(x) {
		var n = toFiniteNum(x);
		return (n != null) ? n.toFixed(2) : null;
	}).filter(function(x) { return x != null; });
	return parts.length ? parts.join(' / ') : '—';
}

function fmtMemKb(kb) {
	var n = toNonNegNum(kb);
	return (n != null) ? fmtBytes(n * 1024) : '—';
}

function renderSysCard(sys) {
	var mem = prop(sys, 'mem', null) || sys;
	var cpu = toFiniteNum(prop(sys, 'cpu_pct', null));
	var totKb = toNonNegNum(prop(mem, 'total_kb', prop(sys, 'mem_total_kb', prop(sys, 'mem_total', null))));
	var availKb = toNonNegNum(prop(mem, 'avail_kb', prop(sys, 'mem_avail_kb', prop(sys, 'mem_available', null))));
	var freeKb = toNonNegNum(prop(mem, 'free_kb', prop(sys, 'mem_free_kb', prop(sys, 'mem_free', null))));
	var cacheKb = toNonNegNum(prop(mem, 'cached_kb', prop(sys, 'mem_cached_kb', prop(sys, 'mem_cached', null))));
	var bufKb = toNonNegNum(prop(mem, 'buffers_kb', prop(sys, 'mem_buffers_kb', prop(sys, 'mem_buffers', null))));
	var usedKb = (totKb != null && availKb != null && totKb >= availKb) ? (totKb - availKb) : null;
	return E('div', { class: 'temp-subcard' }, [
		E('h4', {}, 'CPU, Load & Memory'),
		E('table', { class: 'temp-kv' }, [
			kvRow('Uptime', fmtUptime(prop(sys, 'uptime_s', null))),
			kvRow('CPU Usage', (cpu != null) ? (cpu.toFixed(1) + ' %') : '—'),
			kvRow('Load Average', fmtLoadAvg(prop(sys, 'load', prop(sys, 'loadavg', [])))),
			kvRow('RAM Used / Total', fmtMemKb(usedKb) + ' / ' + fmtMemKb(totKb)),
			kvRow('RAM Avail / Free', fmtMemKb(availKb) + ' / ' + fmtMemKb(freeKb)),
			kvRow('Cache / Buffers', fmtMemKb(cacheKb) + ' / ' + fmtMemKb(bufKb))
		])
	]);
}

function addPonCounterRow(rows, label, val) {
	var n = toNonNegNum(val);
	if (n != null)
		rows.push(kvRow(label, String(Math.floor(n))));
}

function appendPonSafetyRows(rows, sf) {
	if (!sf || sf.valid === false)
		return;
	var tripped = !!sf.tripped;
	rows.push(kvRow('TX Safety', badge(tripped ? ('TRIPPED: ' + (sf.reason || 'fault')) : 'OK', tripped ? 'crit' : 'ok')));
	rows.push(kvRow('Trips / Max Limits', String(prop(sf, 'trips', 0)) + '  •  ' +
		prop(sf, 'max_temp_c', '—') + ' °C / ' + prop(sf, 'max_bias_ma', '—') + ' mA'));
}

function renderPonCard(pon) {
	if (!pon || pon.present === false)
		return null;
	var rows = [];
	appendPonSafetyRows(rows, prop(pon, 'tx_safety', prop(pon, 'safety', null)));
	addPonCounterRow(rows, 'FEC Corrected', pon.fec_corr);
	addPonCounterRow(rows, 'FEC Uncorrected', pon.fec_uncorr);
	addPonCounterRow(rows, 'CRC8 Errors', pon.crc8);
	addPonCounterRow(rows, 'PBO Counter', pon.pbo_cnt);
	if (!rows.length)
		return null;
	return E('div', { class: 'temp-subcard' }, [
		E('h4', {}, 'PON Safety, FEC & PBO'),
		E('table', { class: 'temp-kv' }, rows)
	]);
}

function renderNetTable(nets) {
	if (!Array.isArray(nets) || !nets.length)
		return null;
	var hdr = E('tr', { class: 'tr table-titles' }, [
		'Interface', 'Carrier', 'RX Bytes', 'TX Bytes', 'RX / TX Err', 'RX / TX Drop'
	].map(function(h) { return E('th', { class: 'th' }, h); }));
	var rows = nets.map(function(n) {
		var carrier = prop(n, 'carrier', -1);
		var cBadge = (carrier === 1) ? badge('UP', 'ok') : (carrier === 0 ? badge('DOWN', 'warn') : badge('—', 'unsupported'));
		return E('tr', { class: 'tr' }, [
			E('td', { class: 'td temp-mono' }, prop(n, 'iface', '—')),
			E('td', { class: 'td' }, cBadge),
			E('td', { class: 'td' }, fmtBytes(prop(n, 'rx_bytes', null))),
			E('td', { class: 'td' }, fmtBytes(prop(n, 'tx_bytes', null))),
			E('td', { class: 'td' }, String(prop(n, 'rx_err', 0)) + ' / ' + String(prop(n, 'tx_err', 0))),
			E('td', { class: 'td' }, String(prop(n, 'rx_drop', 0)) + ' / ' + String(prop(n, 'tx_drop', 0)))
		]);
	});
	return E('div', { class: 'temp-subcard' }, [
		E('h4', {}, 'Network Interfaces'),
		E('div', { class: 'temp-table-wrap' }, [
			E('table', { class: 'table' }, [hdr].concat(rows))
		])
	]);
}

function renderSystemSection(st) {
	var sys = prop(st, 'sys', prop(st, 'system', null)) || st;
	var nets = prop(st, 'net', prop(sys, 'netdevs', [])) || [];
	var pon = prop(prop(st, 'extra', null), 'pon', null);
	var cards = [renderSysCard(sys)];
	var ponCard = renderPonCard(pon);
	if (ponCard)
		cards.push(ponCard);
	var bodyKids = [E('div', { class: 'temp-sys-grid' }, cards)];
	var netTbl = renderNetTable(nets);
	if (netTbl)
		bodyKids.push(netTbl);
	return E('details', { class: 'temp-details' }, [
		E('summary', {}, 'System & Interface Telemetry'),
		E('div', { class: 'temp-details-body' }, bodyKids)
	]);
}

function csvEscape(v) {
	var s = (v == null) ? '' : String(v);
	if (/[",\r\n]/.test(s))
		return '"' + s.replace(/"/g, '""') + '"';
	return s;
}

function buildFallbackCsv(sensors) {
	var hdr = ['id', 'label', 'chip', 'group', 'source', 'value', 'unit', 'min', 'max', 'avg', 'count', 'status'];
	var lines = [hdr.join(',')];
	sensors.forEach(function(s) {
		lines.push(hdr.map(function(k) { return csvEscape(s[k]); }).join(','));
	});
	return lines.join('\n') + '\n';
}

function triggerDownload(text, mime, filename) {
	var blob = new Blob([text], { type: mime });
	var url = URL.createObjectURL(blob);
	var a = document.createElement('a');
	a.href = url;
	a.download = filename;
	a.click();
	URL.revokeObjectURL(url);
}

function fetchSensorHistories(sensors) {
	var map = {};
	var jobs = sensors.map(function(s) {
		return L.resolveDefault(callHistory(s.id, HIST_LIMIT), null).then(function(res) {
			if (res && !res.error)
				map[s.id] = res;
		});
	});
	return Promise.all(jobs).then(function() { return map; });
}

return view.extend({
	pollFn: null,
	pollIv: 5,
	curState: {},
	histMap: {},

	load: function() {
		loadStylesheet();
		return Promise.all([
			L.resolveDefault(callStatus(), { error: 'tempd_unavailable', sensors: [] }),
			L.resolveDefault(uci.load('temp'), null)
		]);
	},

	setRefreshInterval: function(sec, refreshFn, toastEl) {
		if (this.pollFn && typeof poll.remove === 'function')
			poll.remove(this.pollFn);
		this.pollIv = sec;
		if (sec > 0) {
			this.pollFn = refreshFn;
			poll.add(refreshFn, sec);
			toastEl.textContent = 'Refresh: every ' + sec + 's';
		} else {
			this.pollFn = null;
			toastEl.textContent = 'Refresh paused';
		}
	},

	handleExport: function(fmt, toastEl) {
		var self = this;
		var mime = (fmt === 'csv') ? 'text/csv' : 'application/json';
		toastEl.textContent = 'Exporting ' + fmt.toUpperCase() + '...';
		return L.resolveDefault(callExport(fmt), null).then(function(res) {
			var payload = '';
			if (res && res.data && !res.error)
				payload = res.data;
			else if (fmt === 'csv')
				payload = buildFallbackCsv(prop(self.curState, 'sensors', []));
			else
				payload = JSON.stringify(self.curState, null, 2) + '\n';
			triggerDownload(payload, mime, 'temp-telemetry-' + Date.now() + '.' + fmt);
			toastEl.textContent = 'Exported ' + fmt.toUpperCase() + (res && res.data ? '' : ' (snapshot)');
		});
	},

	handleReset: function(refreshFn, toastEl) {
		toastEl.textContent = 'Resetting stats...';
		return L.resolveDefault(callResetStats(), { error: 'tempd_unavailable' }).then(function(res) {
			if (res && !res.error && res.ok !== false) {
				toastEl.textContent = 'Min/Max/Avg counters reset.';
				return refreshFn();
			}
			toastEl.textContent = 'Reset unavailable: ' + prop(res, 'error', 'failed');
			return null;
		});
	},

	buildToolbar: function(refreshFn, toastEl) {
		var self = this;
		var sel = E('select', {
			class: 'cbi-input-select temp-iv-select',
			'aria-label': 'Refresh interval',
			change: function(ev) {
				self.setRefreshInterval(Number(ev.target.value) || 0, refreshFn, toastEl);
			}
		}, [
			E('option', { value: '2', selected: this.pollIv === 2 ? 'selected' : null }, '2s'),
			E('option', { value: '5', selected: this.pollIv === 5 ? 'selected' : null }, '5s'),
			E('option', { value: '10', selected: this.pollIv === 10 ? 'selected' : null }, '10s'),
			E('option', { value: '30', selected: this.pollIv === 30 ? 'selected' : null }, '30s'),
			E('option', { value: '0', selected: this.pollIv === 0 ? 'selected' : null }, 'Pause')
		]);
		return E('div', { class: 'temp-toolbar' }, [
			sel,
			E('button', {
				class: 'btn cbi-button-neutral',
				click: function() { self.handleReset(refreshFn, toastEl); }
			}, 'Reset Min/Max/Avg'),
			E('button', {
				class: 'btn cbi-button-action',
				click: function() { self.handleExport('json', toastEl); }
			}, 'Export JSON'),
			E('button', {
				class: 'btn cbi-button-action',
				click: function() { self.handleExport('csv', toastEl); }
			}, 'Export CSV'),
			toastEl
		]);
	},

	renderContent: function(slots, st, histMap) {
		var sensors = Array.isArray(st.sensors) ? st.sensors : [];
		var fallback = st.error === 'tempd_unavailable' || st.backend === 'sysfs_fallback';
		var ramTxt = fmtBytes(prop(st, 'ram_bytes', 0));
		var banner = fallback
			? E('div', { class: 'temp-banner' }, 'tempd daemon unavailable — showing read-only sysfs hwmon/thermal fallback where present.')
			: E('div', {});
		dom.content(slots.meta, [
			E('span', {}, 'Sensors: ' + sensors.length),
			E('span', {}, 'RAM Buffer: ' + ramTxt + (fallback ? ' (fallback)' : '')),
			fallback ? badge('Sysfs Fallback', 'warn') : badge('tempd Active', 'ok')
		]);
		dom.content(slots.banner, banner);
		dom.content(slots.sensors, renderSensorsSection(sensors));
		dom.content(slots.charts, renderChartsSection(sensors, histMap || {}));
		dom.content(slots.system, renderSystemSection(st));
	},

	render: function(data) {
		var self = this;
		this.curState = (data && data[0]) ? data[0] : { error: 'tempd_unavailable', sensors: [] };
		var cfgIv = toFiniteNum(uci.get ? uci.get('temp', 'main', 'interval_sec') : null);
		if (cfgIv != null && [2, 5, 10, 30].indexOf(cfgIv) >= 0)
			this.pollIv = cfgIv;

		var toastEl = E('span', { class: 'temp-toast' }, '');
		var slots = {
			meta: E('div', { class: 'temp-hero-meta' }, []),
			banner: E('div', {}),
			sensors: E('div', {}),
			charts: E('div', {}),
			system: E('div', {})
		};
		var refreshFn = function() {
			return L.resolveDefault(callStatus(), { error: 'tempd_unavailable', sensors: [] }).then(function(st) {
				self.curState = st || { sensors: [] };
				var sens = Array.isArray(self.curState.sensors) ? self.curState.sensors : [];
				return fetchSensorHistories(sens).then(function(hm) {
					self.histMap = hm;
					self.renderContent(slots, self.curState, hm);
				});
			});
		};
		var hero = E('div', { class: 'temp-hero' }, [slots.meta, this.buildToolbar(refreshFn, toastEl)]);
		this.renderContent(slots, this.curState, this.histMap);
		if (this.pollIv > 0) {
			this.pollFn = refreshFn;
			poll.add(refreshFn, this.pollIv);
		}
		return E('div', { class: 'cbi-map' }, [
			E('h2', {}, 'Temperatures & Sensors'),
			E('div', { class: 'temp-root' }, [hero, slots.banner, slots.sensors, slots.charts, slots.system])
		]);
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
