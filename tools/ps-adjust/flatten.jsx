// Photoshop side of the PSB oracle: a copy of a document that is flattened and saved. A layered
// save does not always recompose the composite stored inside the file (the drop-shadow fixture came
// out without its shadow), so when a file's own merged image cannot be trusted this is the
// comparison that can.
// Loaded with $.evalFile by flatten.ps1, which calls run(source, out).
function run(src, out) {
	app.preferences.rulerUnits = Units.PIXELS;
	app.preferences.maximizeCompatibility = QueryStateType.ALWAYS;
	var doc = app.open(new File(src));
	var flat = doc.duplicate('flat');
	flat.flatten();
	var o = new PhotoshopSaveOptions();
	o.layers = false;
	o.alphaChannels = false;
	flat.saveAs(new File(out), o, true);
	flat.close(SaveOptions.DONOTSAVECHANGES);
	doc.close(SaveOptions.DONOTSAVECHANGES);
	return 'ok ' + out;
}
