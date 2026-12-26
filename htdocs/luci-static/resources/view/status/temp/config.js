/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';
'require view';
'require form';
'require uci';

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

function addCollectorOptions(s) {
	var o = s.option(form.Flag, 'enabled', 'Enable tempd daemon',
		'Start the lightweight live-only thermal and sensor telemetry reader at boot.');
	o.default = '1';
	o.rmempty = false;

	o = s.option(form.Flag, 'verbose_log', 'Verbose Logging (logread)',
		'Enable detailed tempd IPC and daemon syslog output in logread (1 = verbose, 0 = quiet). Applying reloads /etc/init.d/tempd.');
	o.default = '1';
	o.rmempty = false;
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
}

return view.extend({
	load: function() {
		loadStylesheet();
		return uci.load('temp');
	},

	render: function() {
		var m = new form.Map('temp', 'Temperatures & Sensors Configuration',
			'Configure live-only tempd daemon state, syslog verbosity, and thermal alert thresholds. Applying reloads /etc/init.d/tempd.');

		var s = m.section(form.NamedSection, 'main', 'temp', 'Collector Settings');
		s.addremove = false;

		addCollectorOptions(s);
		addThresholdOptions(s);

		return m.render();
	}
});
