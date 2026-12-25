/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';
'require view';
'require form';
'require uci';

var RING_HDR_BYTES = 52;
var SAMPLE_BYTES = 4;
var TICK_TS_BYTES = 8;
var TYPICAL_SENSORS = 8;
var MAX_SENSORS = 64;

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

function toPosInt(v, def) {
	var n = Number(v);
	if (!Number.isFinite(n) || n <= 0)
		return def;
	return Math.floor(n);
}

function fmtBytes(b) {
	if (!Number.isFinite(b) || b < 0)
		return '0 B';
	if (b >= 1048576)
		return (b / 1048576).toFixed(2) + ' MiB';
	if (b >= 1024)
		return (b / 1024).toFixed(1) + ' KiB';
	return Math.round(b) + ' B';
}

function estimateRamText(samples, intervalSec) {
	var n = toPosInt(samples, 720);
	var iv = toPosInt(intervalSec, 5);
	var perSensor = RING_HDR_BYTES + n * SAMPLE_BYTES;
	var typBytes = perSensor * TYPICAL_SENSORS + n * TICK_TS_BYTES;
	var maxBytes = perSensor * MAX_SENSORS + n * TICK_TS_BYTES;
	var mins = ((n * iv) / 60).toFixed(1);
	return 'Estimated RAM buffer for ' + n + ' samples (~' + mins + ' min @ ' + iv + 's): ' +
		fmtBytes(typBytes) + ' (8 sensors) up to ' + fmtBytes(maxBytes) + ' (64 sensors max).';
}

function addCollectorOptions(s) {
	var o = s.option(form.Flag, 'enabled', 'Enable tempd daemon',
		'Start the lightweight RAM-only thermal and sensor telemetry collector at boot.');
	o.default = '1';
	o.rmempty = false;

	o = s.option(form.Value, 'interval_sec', 'Sample Interval (seconds)',
		'Polling cadence for hwmon, thermal_zone, debugfs, and system counters (1-3600 s).');
	o.datatype = 'range(1,3600)';
	o.default = '5';
	o.rmempty = false;

	o = s.option(form.Value, 'history_samples', 'In-RAM Ring Buffer Samples',
		'Per-sensor circular buffer depth stored strictly in RAM (16-4096 samples; default 720 = 1 h @ 5 s).');
	o.datatype = 'range(16,4096)';
	o.default = '720';
	o.rmempty = false;

	var prev = s.option(form.DummyValue, '_ram_preview', 'RAM Budget Preview');
	prev.rawhtml = false;
	prev.cfgvalue = function(sectionId) {
		var ns = uci.get('temp', sectionId, 'history_samples') || '720';
		var iv = uci.get('temp', sectionId, 'interval_sec') || '5';
		return estimateRamText(ns, iv);
	};
}

function addThresholdOptions(s) {
	var o = s.option(form.Value, 'warn_temp_c', 'Warning Temperature Threshold (°C)',
		'Highlight sensors without hardware max limits as Warn at or above this temperature.');
	o.datatype = 'range(-40,150)';
	o.default = '70';

	o = s.option(form.Value, 'crit_temp_c', 'Critical Temperature Threshold (°C)',
		'Highlight sensors without hardware crit limits as Crit at or above this temperature.');
	o.datatype = 'range(-40,150)';
	o.default = '85';

	o = s.option(form.Flag, 'flash_persist', 'Persist History to Flash (Not Recommended)',
		'WARNING: Keep disabled (0) on SPI NOR/NAND routers. Periodic writes cause flash wear and reduce chip lifespan; RAM-only buffering is strongly recommended.');
	o.default = '0';
	o.rmempty = false;
}

return view.extend({
	load: function() {
		loadStylesheet();
		return uci.load('temp');
	},

	render: function() {
		var m = new form.Map('temp', 'Temperatures & Sensors Configuration',
			'Configure sampling interval, RAM ring-buffer retention, thermal alert thresholds, and flash persistence policy.');

		var s = m.section(form.NamedSection, 'main', 'temp', 'Collector Settings');
		s.addremove = false;

		addCollectorOptions(s);
		addThresholdOptions(s);

		return m.render();
	}
});
