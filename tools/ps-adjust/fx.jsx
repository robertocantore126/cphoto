// Photoshop side of cphoto's layer-effects gate: one PSD per effect kind, a photo plus a filled
// rectangle layer carrying one layer style. Photoshop's saved composite is the oracle.
// Loaded with $.evalFile by every DoJavaScript call from make-fx.ps1.
function c(s) { return charIDToTypeID(s); }
function s(x) { return stringIDToTypeID(x); }

function rgb(r, g, b) {
	var d = new ActionDescriptor();
	d.putDouble(c('Rd  '), r); d.putDouble(c('Grn '), g); d.putDouble(c('Bl  '), b);
	return d;
}
function pct(d, k, v) { d.putUnitDouble(c(k), c('#Prc'), v); }
function px(d, k, v) { d.putUnitDouble(c(k), c('#Pxl'), v); }
function ang(d, k, v) { d.putUnitDouble(c(k), c('#Ang'), v); }

// A Linear (identity) contour under `key`.
function contour(d, key) {
	var a = new ActionDescriptor();
	a.putString(c('Nm  '), 'Linear');
	a.putEnumerated(c('GrdF'), c('GrdF'), c('CstS'));
	a.putDouble(c('Intr'), 0);
	var pts = new ActionList();
	for (var i = 0; i < 2; i++) {
		var p = new ActionDescriptor();
		p.putDouble(c('Hrzn'), i * 255); p.putDouble(c('Vrtc'), i * 255);
		pts.putObject(c('CrPt'), p);
	}
	a.putList(c('Crv '), pts);
	d.putObject(c(key), c('ShpC'), a);
}

function common(d, blend, opacity) {
	d.putBoolean(s('present'), true);
	d.putBoolean(s('showInDialog'), true);
	d.putBoolean(c('enab'), true);
	d.putEnumerated(c('Md  '), c('BlnM'), c(blend));
	pct(d, 'Opct', opacity);
}

var FX = {};
FX.shadow = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Mltp', 75);
	d.putObject(c('Clr '), c('RGBC'), rgb(25, 20, 40));
		d.putBoolean(c('uglg'), false); ang(d, 'lagl', 120); px(d, 'Dstn', 18); px(d, 'Ckmt', 25); px(d, 'blur', 12);
	pct(d, 'Nose', 0); d.putBoolean(c('AntA'), true);
	d.putBoolean(s('layerConceals'), true);
	contour(d, 'TrnS');
	l.putObject(c('DrSh'), c('DrSh'), d);
};
FX.innershadow = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Mltp', 75);
	d.putObject(c('Clr '), c('RGBC'), rgb(40, 20, 10));
		d.putBoolean(c('uglg'), false); ang(d, 'lagl', 120); px(d, 'Dstn', 10); px(d, 'Ckmt', 10); px(d, 'blur', 8);
	pct(d, 'Nose', 0); d.putBoolean(c('AntA'), true);
	contour(d, 'TrnS');
	l.putObject(c('IrSh'), c('IrSh'), d);
};
FX.glow = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Scrn', 80);
	d.putObject(c('Clr '), c('RGBC'), rgb(255, 170, 40));
	d.putEnumerated(c('GlwT'), c('BETE'), c('SfBL'));
	px(d, 'Ckmt', 15); px(d, 'blur', 18); pct(d, 'Inpr', 60);
	pct(d, 'Nose', 0); pct(d, 'ShdN', 0); d.putBoolean(c('AntA'), true);
	contour(d, 'TrnS');
	l.putObject(c('OrGl'), c('OrGl'), d);
};
FX.innerglow = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Scrn', 80);
	d.putObject(c('Clr '), c('RGBC'), rgb(60, 200, 255));
	d.putEnumerated(c('GlwT'), c('BETE'), c('SfBL'));
	d.putEnumerated(c('glwS'), c('IGSr'), c('SrcE'));
	px(d, 'Ckmt', 10); px(d, 'blur', 14); pct(d, 'Inpr', 50);
	pct(d, 'Nose', 0); pct(d, 'ShdN', 0); d.putBoolean(c('AntA'), true);
	contour(d, 'TrnS');
	l.putObject(c('IrGl'), c('IrGl'), d);
};
FX.overlay = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Nrml', 100);
	d.putObject(c('Clr '), c('RGBC'), rgb(230, 30, 120));
	l.putObject(c('SoFi'), c('SoFi'), d);
};
FX.stroke = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Nrml', 100);
	d.putEnumerated(c('Styl'), c('FStl'), c('OutF'));
	px(d, 'Sz  ', 8);
	d.putEnumerated(c('PntT'), c('FrFl'), c('SClr'));
	d.putObject(c('Clr '), c('RGBC'), rgb(250, 220, 40));
	d.putBoolean(s('overprint'), false);
	l.putObject(c('FrFX'), c('FrFX'), d);
};
FX.satin = function (l) {
	var d = new ActionDescriptor();
	common(d, 'Mltp', 60);
	d.putObject(c('Clr '), c('RGBC'), rgb(120, 40, 200));
	ang(d, 'lagl', 19); px(d, 'Dstn', 14); px(d, 'blur', 12);
	d.putBoolean(c('Invr'), false); d.putBoolean(c('AntA'), true);
	contour(d, 'MpgS');
	l.putObject(c('ChFX'), c('ChFX'), d);
};
function bevel(l, style, tech) {
	var d = new ActionDescriptor();
	d.putBoolean(s('present'), true);
	d.putBoolean(s('showInDialog'), true);
	d.putBoolean(c('enab'), true);
	// bvlT: SfBL = Smooth, PrBL = Chisel Hard, Slmt = Chisel Soft.
	d.putEnumerated(c('bvlT'), c('bvlT'), c(tech || 'SfBL'));
	d.putEnumerated(c('bvlS'), c('BESl'), c(style));
	ang(d, 'lagl', 120); ang(d, 'Lald', 30);
	pct(d, 'srgR', 150); px(d, 'blur', 10); px(d, 'Sftn', 2);
	d.putEnumerated(c('bvlD'), c('BESs'), c('In  '));
	/* Global light off as well: otherwise Photoshop draws with the document's own angle and still
	 * writes `lagl` 120 into the file, which is how the first bevel fixtures came out lit from the
	 * wrong side. */
	d.putBoolean(c('uglg'), false);
	d.putEnumerated(c('hglM'), c('BlnM'), c('Scrn'));
	d.putObject(c('hglC'), c('RGBC'), rgb(255, 255, 255)); pct(d, 'hglO', 75);
	d.putEnumerated(c('sdwM'), c('BlnM'), c('Mltp'));
	d.putObject(c('sdwC'), c('RGBC'), rgb(0, 0, 0)); pct(d, 'sdwO', 75);
	contour(d, 'TrnS');
	d.putBoolean(s('useTexture'), false);
	l.putObject(c('ebbl'), c('ebbl'), d);
}
FX.bevel = function (l) { bevel(l, 'InrB'); };
FX.emboss = function (l) { bevel(l, 'Embs'); };
// The chiselled techniques are the ones whose ramps read the distance to the edge.
FX['bevel-chisel'] = function (l) { bevel(l, 'InrB', 'PrBL'); };
FX['bevel-chisel-soft'] = function (l) { bevel(l, 'InrB', 'Slmt'); };

function setStyle(lfx) {
	var r = new ActionReference();
	r.putProperty(c('Prpr'), c('Lefx'));
	r.putEnumerated(c('Lyr '), c('Ordn'), c('Trgt'));
	var d = new ActionDescriptor();
	d.putReference(c('null'), r);
	d.putObject(c('T   '), c('Lefx'), lfx);
	executeAction(c('setd'), d, DialogModes.NO);
}

function run(name, src, outdir) {
	app.preferences.rulerUnits = Units.PIXELS;
	app.preferences.maximizeCompatibility = QueryStateType.ALWAYS;
	var doc = app.open(new File(src));
	doc.resizeImage(UnitValue(640, 'px'), null, 72, ResampleMethod.BICUBIC);
	var lay = doc.artLayers.add();
	doc.activeLayer = lay;
	// -aa fills the selection with anti-aliasing on: the edge pixels are partly covered, which is
	// what the chiselled bevels' edge refinement reads (psd_fx_dist.c). Without it Photoshop fills
	// a hard edge and the layer's alpha is 0 or 255 only.
	var aa = name.indexOf('-aa') >= 0;
	doc.selection.select([[100, 100], [420, 100], [420, 330], [100, 330]], SelectionType.REPLACE, 0, aa);
	var f = new SolidColor();
	f.rgb.hexValue = '3A7BD5';
	doc.selection.fill(f);
	doc.selection.deselect();
	// A rotated rectangle has anti-aliased oblique edges, which is where a chiselled bevel's ramps
	// follow the pixel staircase unless the edge is placed by its coverage (<kind>-rot).
	if (name.indexOf('-rot') >= 0) doc.activeLayer.rotate(20);
	// A soft-edged layer with scattered faint pixels around it, as a pasted cut-out has (Rob's heart,
	// 2026-11-15): the stroke has to decide where the edge of a blurred, speckled alpha is (<kind>-soft).
	if (name.indexOf('-soft') >= 0) {
		doc.activeLayer.applyGaussianBlur(6);
		doc.selection.select([[60, 60], [460, 60], [460, 370], [60, 370]], SelectionType.REPLACE, 0, false);
		doc.selection.fill(f, ColorBlendMode.DISSOLVE, 3, false); /* scattered pixels round the shape */
		doc.selection.deselect();
	}
	var lfx = new ActionDescriptor();
	pct(lfx, 'Scl ', 100);
	lfx.putBoolean(s('masterFXSwitch'), true);
	FX[name.replace('-rot', '').replace('-aa', '').replace('-soft', '')](lfx);
	setStyle(lfx);
	var file = new File(outdir + '/' + name + '.psd');
	var o = new PhotoshopSaveOptions();
	o.layers = true;
	doc.saveAs(file, o, true);
	// A layered save does not always recomposite its merged image after a style is set (the drop
	// shadow fixture came out without its shadow), so flatten a duplicate and save that as the
	// oracle: <name>-flat.psd, same pixels, no layer styles left to argue about.
	var flat = doc.duplicate(name + ' flat');
	flat.flatten();
	var fo = new PhotoshopSaveOptions();
	fo.layers = false;
	flat.saveAs(new File(outdir + '/' + name + '-flat.psd'), fo, true);
	flat.close(SaveOptions.DONOTSAVECHANGES);
	doc.close(SaveOptions.DONOTSAVECHANGES);
	return 'ok';
}
