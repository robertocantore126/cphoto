// Photoshop side of cphoto's adjustment-layer gate: one PSD per adjustment kind, a photo plus one
// adjustment layer with non-default settings. Photoshop's saved composite is the oracle.
// Loaded with $.evalFile by every DoJavaScript call from make.ps1.
function c(s) { return charIDToTypeID(s); }
function s(x) { return stringIDToTypeID(x); }

function base(src, out) {
	app.preferences.rulerUnits = Units.PIXELS;
	app.preferences.maximizeCompatibility = QueryStateType.ALWAYS;
	var d = app.open(new File(src));
	d.resizeImage(UnitValue(640, "px"), null, 72, ResampleMethod.BICUBIC);
	return d;
}

function makeAdj(typeId, settings) {
	var d = new ActionDescriptor();
	var r = new ActionReference();
	r.putClass(c('AdjL'));
	d.putReference(c('null'), r);
	var u = new ActionDescriptor();
	u.putObject(c('Type'), typeId, settings);
	d.putObject(c('Usng'), c('AdjL'), u);
	executeAction(c('Mk  '), d, DialogModes.NO);
}

function chanRef(name) {
	var r = new ActionReference();
	r.putEnumerated(c('Chnl'), c('Chnl'), c(name));
	return r;
}

function pct(d, k, v) { d.putUnitDouble(c(k), c('#Prc'), v); }

var R = {};
R.invert = function () { makeAdj(c('Invr'), new ActionDescriptor()); };
R.posterize = function () { var d = new ActionDescriptor(); d.putInteger(c('Lvls'), 5); makeAdj(c('Pstr'), d); };
R.threshold = function () { var d = new ActionDescriptor(); d.putInteger(c('Lvl '), 140); makeAdj(c('Thrs'), d); };
R.levels = function () {
	var d = new ActionDescriptor(), l = new ActionList();
	function rec(ch, i0, i1, g, o0, o1) {
		var a = new ActionDescriptor();
		a.putReference(c('Chnl'), chanRef(ch));
		var inp = new ActionList(); inp.putInteger(i0); inp.putInteger(i1); a.putList(c('Inpt'), inp);
		a.putDouble(c('Gmm '), g);
		var o = new ActionList(); o.putInteger(o0); o.putInteger(o1); a.putList(c('Otpt'), o);
		l.putObject(c('LvlA'), a);
	}
	rec('Cmps', 20, 230, 1.3, 10, 245);
	rec('Rd  ', 0, 240, 0.8, 0, 255);
	rec('Bl  ', 15, 255, 1.0, 0, 235);
	d.putList(c('Adjs'), l);
	makeAdj(c('Lvls'), d);
};
R.curves = function () {
	var d = new ActionDescriptor(), l = new ActionList();
	function crv(ch, pts) {
		var a = new ActionDescriptor();
		a.putReference(c('Chnl'), chanRef(ch));
		var p = new ActionList();
		for (var i = 0; i < pts.length; i += 2) {
			var q = new ActionDescriptor();
			q.putDouble(c('Hrzn'), pts[i]); q.putDouble(c('Vrtc'), pts[i + 1]);
			p.putObject(c('Pnt '), q);
		}
		a.putList(c('Crv '), p);
		l.putObject(c('CrvA'), a);
	}
	crv('Cmps', [0, 0, 64, 40, 128, 140, 200, 230, 255, 255]);
	crv('Grn ', [0, 10, 128, 120, 255, 250]);
	d.putList(c('Adjs'), l);
	makeAdj(c('Crvs'), d);
};
R.huesat = function () {
	var d = new ActionDescriptor(), l = new ActionList(), a = new ActionDescriptor();
	d.putBoolean(c('Clrz'), false);
	a.putInteger(c('H   '), 35); a.putInteger(c('Strt'), 30); a.putInteger(c('Lght'), -10);
	l.putObject(c('Hst2'), a);
	d.putList(c('Adjs'), l);
	makeAdj(c('HStr'), d);
};
R.colorize = function () {
	var d = new ActionDescriptor(), l = new ActionList(), a = new ActionDescriptor();
	d.putBoolean(c('Clrz'), true);
	a.putInteger(c('H   '), 200); a.putInteger(c('Strt'), 40); a.putInteger(c('Lght'), 5);
	l.putObject(c('Hst2'), a);
	d.putList(c('Adjs'), l);
	makeAdj(c('HStr'), d);
};
R.balance = function () {
	var d = new ActionDescriptor();
	function three(k, a, b, cc) { var l = new ActionList(); l.putInteger(a); l.putInteger(b); l.putInteger(cc); d.putList(c(k), l); }
	three('ShdL', 20, -10, 5); three('MdtL', -15, 25, 10); three('HghL', 5, 0, -20);
	d.putBoolean(c('PrsL'), true);
	makeAdj(c('ClrB'), d);
};
R.brightness = function () {
	var d = new ActionDescriptor();
	d.putInteger(c('Brgh'), 40); d.putInteger(c('Cntr'), 30); d.putBoolean(s('useLegacy'), false);
	makeAdj(c('BrgC'), d);
};
R.exposure = function () {
	var d = new ActionDescriptor();
	d.putDouble(c('Exps'), 0.7); d.putDouble(c('Ofst'), -0.02); d.putDouble(s('gammaCorrection'), 1.2);
	makeAdj(c('Exps'), d);
};
R.vibrance = function () {
	var d = new ActionDescriptor();
	d.putInteger(s('vibrance'), 60); d.putInteger(c('Strt'), -20);
	makeAdj(s('vibrance'), d);
};
R.blackwhite = function () {
	var d = new ActionDescriptor();
	d.putInteger(c('Rd  '), 70); d.putInteger(c('Yllw'), 40); d.putInteger(c('Grn '), 20);
	d.putInteger(c('Cyn '), 80); d.putInteger(c('Bl  '), 10); d.putInteger(c('Mgnt'), 50);
	d.putBoolean(s('useTint'), false);
	makeAdj(c('BanW'), d);
};
R.photofilter = function () {
	var d = new ActionDescriptor(), col = new ActionDescriptor();
	col.putDouble(c('Rd  '), 236); col.putDouble(c('Grn '), 138); col.putDouble(c('Bl  '), 0);
	d.putObject(c('Clr '), c('RGBC'), col);
	d.putInteger(c('Dnst'), 40); d.putBoolean(c('PrsL'), true);
	makeAdj(s('photoFilter'), d);
};
R.mixer = function () {
	var d = new ActionDescriptor();
	d.putBoolean(c('Mnch'), false);
	function row(k, r, g, b, k0) { var o = new ActionDescriptor(); pct(o, 'Rd  ', r); pct(o, 'Grn ', g); pct(o, 'Bl  ', b); pct(o, 'Cnst', k0); d.putObject(c(k), c('ChMx'), o); }
	row('RdOt', 80, 30, -10, 0); row('GrnO', 10, 90, 0, 5); row('BlOt', 0, 20, 70, 0);
	makeAdj(c('ChnM'), d);
};
R.selective = function () {
	var d = new ActionDescriptor(), l = new ActionList();
	d.putEnumerated(c('Mthd'), c('CrcM'), c('Rltv'));
	function rng(name, cy, mg, ye, bk) {
		var a = new ActionDescriptor();
		a.putEnumerated(c('Clrs'), c('Clrs'), c(name));
		pct(a, 'Cyn ', cy); pct(a, 'Mgnt', mg); pct(a, 'Ylw ', ye); pct(a, 'Blck', bk);
		l.putObject(c('ClrC'), a);
	}
	rng('Rds ', -20, 10, 15, 0); rng('Ylws', 10, -10, 0, 5); rng('Ntrl', 0, 5, -5, 0);
	d.putList(c('ClrC'), l);
	makeAdj(c('SlcC'), d);
};
R.gradmap = function () {
	var d = new ActionDescriptor(), g = new ActionDescriptor(), stops = new ActionList(), ts = new ActionList();
	g.putString(c('Nm  '), 'cphoto');
	g.putEnumerated(c('GrdF'), c('GrdF'), c('CstS'));
	g.putDouble(c('Intr'), 0); // Smoothness 0: linear in sRGB
	function stop(loc, r, gg, b) {
		var o = new ActionDescriptor(), col = new ActionDescriptor();
		col.putDouble(c('Rd  '), r); col.putDouble(c('Grn '), gg); col.putDouble(c('Bl  '), b);
		o.putObject(c('Clr '), c('RGBC'), col);
		o.putEnumerated(c('Type'), c('Clry'), c('UsrS'));
		o.putInteger(c('Lctn'), loc); o.putInteger(c('Mdpn'), 50);
		stops.putObject(c('Clrt'), o);
	}
	stop(0, 30, 10, 80); stop(4096, 250, 220, 120);
	g.putList(c('Clrs'), stops);
	function tstop(loc) { var o = new ActionDescriptor(); pct(o, 'Opct', 100); o.putInteger(c('Lctn'), loc); o.putInteger(c('Mdpn'), 50); ts.putObject(c('TrnS'), o); }
	tstop(0); tstop(4096);
	g.putList(c('Trns'), ts);
	d.putObject(c('Grad'), c('Grdn'), g);
	makeAdj(c('GdMp'), d);
};

function run(name, src, outdir) {
	var doc = base(src);
	R[name]();
	var f = new File(outdir + '/' + name + '.psd');
	var o = new PhotoshopSaveOptions();
	o.layers = true;
	doc.saveAs(f, o, true);
	doc.close(SaveOptions.DONOTSAVECHANGES);
	return 'ok';
}
