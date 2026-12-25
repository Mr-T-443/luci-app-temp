/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';
'require baseclass';
'require rpc';

var callStatus = rpc.declare({ object: 'luci.temp', method: 'status', expect: {} });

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

function isTempSensor(s) {
	if (!s || typeof s !== 'object')
		return false;
	var k = String(prop(s, 'kind', '')).toLowerCase();
	var u = String(prop(s, 'unit', '')).toLowerCase();
	return k === 'temp' || k === 'raw_therm' || u === 'mc' || u === '°c' || u === 'c' || u === 'degc' || u === 'raw';
}

function tempScale(s) {
	var u = String(prop(s, 'unit', '')).toLowerCase();
	if (u === 'mc')
		return { scale: 0.001, unit: '°C', dec: 2 };
	if (u === 'raw' || s.raw || s.calibrated === false || String(prop(s, 'kind', '')).toLowerCase() === 'raw_therm')
		return { scale: 1, unit: 'raw (Uncalibrated)', dec: 0 };
	return { scale: 1, unit: '°C', dec: 2 };
}

function fmtVal(raw, spec) {
	var n = toFiniteNum(raw);
	if (n == null)
		return '—';
	var out = n * spec.scale;
	if (!Number.isFinite(out))
		return '—';
	return out.toFixed(spec.dec) + ' ' + spec.unit;
}

function badgeClass(st) {
	var k = String(st || '').toLowerCase();
	if (k === 'ok') return 'success';
	if (k === 'warn' || k === 'uninit' || k === 'ddm_uninit') return 'warning';
	if (k === 'crit' || k === 'error') return 'important';
	return 'notice';
}

var STATUS_LABELS = {
	crit: 'Crit',
	warn: 'Warn',
	uninit: 'DDM Uninit',
	ddm_uninit: 'DDM Uninit',
	error: 'Error',
	unsupported: 'Unsupported',
	raw: 'Raw'
};

function badgeLabel(st, s) {
	var k = String(st || '').toLowerCase();
	if (STATUS_LABELS[k])
		return STATUS_LABELS[k];
	if (s.raw || s.calibrated === false)
		return 'Raw';
	return 'OK';
}

function makeRow(s) {
	var spec = tempScale(s);
	var st = prop(s, 'status', 'ok');
	return E('tr', { class: 'tr' }, [
		E('td', { class: 'td left' }, prop(s, 'label', prop(s, 'id', 'Sensor'))),
		E('td', { class: 'td left' }, fmtVal(s.value, spec)),
		E('td', { class: 'td left' }, fmtVal(s.min, spec)),
		E('td', { class: 'td left' }, fmtVal(s.max, spec)),
		E('td', { class: 'td left' }, E('span', { class: 'label ' + badgeClass(st) }, badgeLabel(st, s)))
	]);
}

return baseclass.extend({
	title: _('Temperatures & Sensors'),

	load: function() {
		return L.resolveDefault(callStatus(), null);
	},

	render: function(st) {
		var all = (st && Array.isArray(st.sensors)) ? st.sensors : [];
		var temps = all.filter(isTempSensor);
		if (!temps.length)
			return E('div', { class: 'cbi-section' }, 'No temperature sensors available.');

		var hdr = E('tr', { class: 'tr table-titles' }, [
			E('th', { class: 'th left' }, 'Sensor'),
			E('th', { class: 'th left' }, 'Live'),
			E('th', { class: 'th left' }, 'Min'),
			E('th', { class: 'th left' }, 'Max'),
			E('th', { class: 'th left' }, 'Status')
		]);
		return E('table', { class: 'table' }, [hdr].concat(temps.map(makeRow)));
	}
});
