function ViewFinder(controller) {
    this.controller = controller;
    this.panel = null;
    this.canvasContainer = null;
    this.screenSelect = null;
    this.shutterSelect = null;
    this.quickSelect = null;
    this.driveSelect = null;
    this.init();
}

ViewFinder.prototype.init = function () {
    var self = this;
    var hostname = this.controller.hostname;

    var keyInputEnabled = false;
    if (app.hostname == hostname) {
        this.controller.settings.setKeyInputEnabled(true);
        keyInputEnabled = true;
    } else {
        keyInputEnabled = this.controller.settings.getKeyInputEnabled();
    }

    this.panel = new Panel(keyInputEnabled ? 'panel-primary' : 'panel-info',
                           [4,5,6,7,8,9,10,11,12],
                           this.controller.settings.getColSize,
                           this.controller.settings.setColSize);

    this.panel.addFooter();
    var footerRow = $('<div></div>').addClass('row');
    this.panel.footer.append(footerRow);

    $('#panelsArea').append(this.panel.target);

    function setKeyInputEnabledCheck(checked) {
        if (checked) {
            self.keyInputEnabledCheck
                .html('<span class="glyphicon glyphicon-ok"></span>');
        } else {
            self.keyInputEnabledCheck
                .html('<span class="glyphicon glyphicon-ban-circle"></span>');
        }
    }
    this.keyInputEnabledCheck = $('<button type="button"></button>')
        .addClass('btn btn-default btn-xs pull-right')
        .click(function () {
            if (self.controller.isKeyInputEnabled()) {
                self.panel.target.removeClass('panel-primary');
                self.panel.target.addClass('panel-info');
                self.controller.settings.setKeyInputEnabled(false);
                setKeyInputEnabledCheck(false);
            } else {
                self.panel.target.removeClass('panel-info');
                self.panel.target.addClass('panel-primary');
                self.controller.settings.setKeyInputEnabled(true);
                setKeyInputEnabledCheck(true);
            }
            app.controlPanel.updateTitle();
            app.controlPanel.setVisibility();
        });
    setKeyInputEnabledCheck(keyInputEnabled);

    this.panel.heading.append(this.keyInputEnabledCheck);

    this.canvasContainer = $('<div></div>')
                            .addClass('viewfinder col-xs-12');
    this.panel.body.append($('<div></div>')
                            .addClass('row')
                            .append(this.canvasContainer));

    var liveViewValue = this.controller.settings.getLiveView();
    var osdValue = this.controller.settings.getOsd();

    this.screenSelect = $('<select></select>')
        .addClass('selectpicker show-tick')
        .attr('multiple', 'multiple')
        .attr('data-style', 'btn-default btn-xs')
        .attr('data-width', '100%')
        .append($('<optgroup></optgroup>')
                .attr('label', 'LiveView')
                .attr('data-max-options', '1')
                .append($('<option title="LV:ON(HQ)"' +
                          (liveViewValue == 'hq' ? ' selected' : "") +
                          '>ON (High Quality)</option>'))
                .append($('<option title="LV:ON(LQ)"' +
                          (liveViewValue == 'lq' ? ' selected' : "") +
                          '>ON (Low Quality)</option>'))
                .append($('<option title="LV:OFF"' +
                          (liveViewValue == 'hide' ? ' selected' : "") +
                          '>OFF</option>')))
        .append($('<optgroup></optgroup>')
                .attr('label', 'OSD')
                .attr('data-max-options', '1')
                .append($('<option title="OSD:ON"' +
                          (osdValue == 'show' ? ' selected' : "") +
                          '>ON</option>'))
                .append($('<option title="OSD:OFF"' +
                          (osdValue == 'hide' ? ' selected' : "") +
                          '>OFF</option>')))
        .append($('<optgroup></optgroup>')
                .attr('label', 'LCD')
                .attr('data-max-options', '1')
                .append($('<option title="LCD:ON" selected>ON</option>'))
                .append($('<option title="LCD:OFF">OFF</option>'))
                .append($('<option title="LCD:VIDEO">VIDEO ONLY</option>')))
        .on('changed.bs.select',
            function (event, clickedIndex, newValue, oldValue) {
                if (newValue == false) {
                    // force selected
                    self.screenSelect[0][clickedIndex].selected = true;
                    self.screenSelect.selectpicker('refresh');
                }
                if (clickedIndex == 0) {
                    self.controller.liveView.start(false);
                } else if (clickedIndex == 1) {
                    self.controller.liveView.start(true);
                } else if (clickedIndex == 2) {
                    self.controller.liveView.stop();
                    self.controller.liveView.setHide();
                } else if (clickedIndex == 3) {
                    self.controller.osd.start();
                    self.setOsdVisible(true);
                } else if (clickedIndex == 4) {
                    self.controller.osd.stop();
                    self.controller.osd.setHide();
                    self.setOsdVisible(false);
                } else if (clickedIndex == 5) {
                    self.controller.controlLcd('on');
                } else if (clickedIndex == 6) {
                    self.controller.controlLcd('off');
                } else if (clickedIndex == 7) {
                    self.controller.controlLcd('video');
                }
            }
        );
    footerRow.append($('<div class="col-xs-6"></div>')
                    .append(this.screenSelect));
    this.screenSelect.selectpicker('refresh');

    this.driveSelect = $('<select></select>')
        .addClass('selectpicker show-tick')
        .attr('title', 'Drive')
        .attr('data-style', 'btn-default btn-xs')
        .attr('data-width', '100%')
        .append($('<option>Single</option>'))
        .append($('<option>Continuous Normal</option>'))
        .append($('<option>Continuous High</option>'))
        .append($('<option>Timer</option>'))
        .append($('<option>Bracket</option>'))
        .on('changed.bs.select',
            function (event, clickedIndex, newValue, oldValue) {
                if (clickedIndex == 1) {
                    app.keyInput.onKey('DRIVE_SINGLE');
                } else if (clickedIndex == 2) {
                    app.keyInput.onKey('DRIVE_CONTI_N');
                } else if (clickedIndex == 3) {
                    app.keyInput.onKey('DRIVE_CONTI_H');
                } else if (clickedIndex == 4) {
                    app.keyInput.onKey('DRIVE_TIMER');
                } else if (clickedIndex == 5) {
                    app.keyInput.onKey('DRIVE_BRACKET');
                }
                if (newValue == true) {
                    // force deselect
                    self.driveSelect[0][clickedIndex].selected = false;
                    self.driveSelect.selectpicker('refresh');
                }
            }
        );
    footerRow.append($('<div class="col-xs-2 nx1-nx500-only"></div>')
                     .append(this.driveSelect));
    this.driveSelect.selectpicker('refresh');

    this.shutterSelect = $('<select></select>')
        .addClass('selectpicker')
        .attr('title', 'Shutter')
        .attr('data-style', 'btn-default btn-xs')
        .attr('data-width', '100%')
        .append($('<option>Silent</option>'))
        .append($('<option>Normal</option>'))
        .on('changed.bs.select',
            function (event, clickedIndex, newValue, oldValue) {
                if (clickedIndex == 1) {
                    self.controller.shutterSetSilent(true);
                } else if (clickedIndex == 2) {
                    self.controller.shutterSetSilent(false);
                }
                if (newValue == true) {
                    // force deselect
                    self.shutterSelect[0][clickedIndex].selected = false;
                    self.shutterSelect.selectpicker('refresh');
                }
            }
        );
    footerRow.append($('<div class="col-xs-2 nx500-only"></div>')
                     .append(this.shutterSelect));
    this.shutterSelect.selectpicker('refresh');

    this.quickSelect = $('<select></select>')
        .addClass('selectpicker')
        .attr('title', 'Quick')
        .attr('data-style', 'btn-default btn-xs')
        .attr('data-width', '100%')
        .append($('<option>AF Mode</option>'))
        .append($('<option>ISO</option>'))
        .append($('<option>White Balance</option>'))
        .append($('<option>Metering</option>'))
        .on('changed.bs.select',
            function (event, clickedIndex, newValue, oldValue) {
                if (clickedIndex == 1) {
                    app.keyInput.onKey('AF_MODE');
                } else if (clickedIndex == 2) {
                    app.keyInput.onKey('ISO');
                } else if (clickedIndex == 3) {
                    app.keyInput.onKey('WB');
                } else if (clickedIndex == 4) {
                    app.keyInput.onKey('METER');
                }
                if (newValue == true) {
                    // force deselect
                    self.quickSelect[0][clickedIndex].selected = false;
                    self.quickSelect.selectpicker('refresh');
                }
            }
        );
    footerRow.append($('<div class="col-xs-2 nx1-only"></div>')
                     .append(this.quickSelect));
    this.quickSelect.selectpicker('refresh');

    this.nameInput = $('<input type="text" placeholder="NAME">')
        .addClass('form-control name-input')
        .val(this.controller.settings.getName())
        .change(function () {
            self.controller.settings.setName(this.value);
            app.controlPanel.updateTitle();
        });
    if (this.controller.isNx300()) {
        footerRow.append($('<div class="col-xs-6"></div>')
                         .append(this.nameInput));
    } else {
        footerRow.append($('<div class="col-xs-2"></div>')
                         .append(this.nameInput));
    }

    this.panel.body.on('hide.bs.collapse', function () {
        self.controller.stopScreen();
    });
    this.panel.body.on('show.bs.collapse', function () {
        self.controller.restartScreen();
    });
}

ViewFinder.prototype.addOsdCanvas = function (canvas) {
    this.canvasContainer.append(canvas);
}

/* OSD ON/OFF: the MJPEG view carries the camera UI on its own overlay layers
   (uiMask/uiRgb) fed by :8082, so OSD OFF must hide those layers and drop the
   ui_stream connection instead of only stopping the old OSD polling canvas.
   The OSD canvas itself stays in place (transparent) for touch/shutter. */
ViewFinder.prototype.setOsdVisible = function (visible) {
    this.osdEnabled = !!visible;
    if (!this.mjpegImg || !this.uiMask) return;
    if (visible) {
        this.afCanvas.show();
        if (this.uiPaused) {
            this.uiPaused = false;
            this.startUiOverlay(this.uiOverlayBase);
        }
    } else {
        this.uiPaused = true;
        /* Let the old OSD polling carry the UI again if :8082 is unreachable
           when OSD is switched back on; activateOverlay() stops it once a
           frame from :8082 lands. */
        if (this.controller.osd) {
            this.controller.osd.streamHasUi = false;
        }
        if (this.stopUiOverlay) this.stopUiOverlay();
        this.uiMask.hide();
        this.uiRgb.hide();
        this.uiMaskCtx.clearRect(0, 0, 800, 480);
        this.uiRgbCtx.clearRect(0, 0, 800, 480);
        this.afCanvas.hide();
        this.afCtx.clearRect(0, 0, 800, 480);
    }
}

ViewFinder.prototype.addLiveViewCanvas = function (canvas) {
    this.canvasContainer.append(canvas);
    if (this.addMjpegView()) {
        /* The NV12 canvas never paints on NX300, yet it still occupies a full
           800x480 slot in normal flow. That empty slot is what pushed the OSD
           overlay and the picture apart, so drop it from the layout. */
        $(canvas).hide();
    }
}

/* NX300 reports sensor_liveview=false, so the NV12 canvas above never paints.
   The camera already runs its own MJPEG proxy on :8081 streaming the native
   LCD buffer, so show that instead.

   The camera UI is NOT in that stream. Compositing it in on the camera (:8083)
   costs 18 KB more per frame, and the camera network stack only pushes
   500~700 KB/s while di-camera-app owns the single core — measured 9.7 fps with
   UI versus 17 fps without, and the whole difference is response bytes.

   So the picture stays a plain video stream and the UI rides on top as two
   layers that are only refetched when the UI changes:
       mask (255-alpha)  mix-blend-mode:multiply      darkens video by (1-alpha)
       rgb  (premultiplied UI on black)  plus-lighter  adds the UI back
   Both layers arrive in one /ui_pair response: RGB is JPEG, alpha is lossless
   PackBits. out = ui + video*(255-a)/255, the same per-pixel result as
   compositing on the camera, but video frames no longer carry the UI.

   The style block pins the layering: the video image stays in flow so it defines
   the container height, the two UI images sit above it, and the OSD canvas stays
   on top for touch. Scoped under .viewfinder. */
ViewFinder.prototype.addMjpegView = function () {
    if (this.mjpegImg) return true;
    if (!this.controller.capabilities || this.controller.capabilities.sensor_liveview !== false) return false;

    var self = this;
    var host = document.location.hostname;
    var urlPlain = 'http://' + host + ':8081/?scale=1';
    var urlOverlay = 'http://' + host + ':8082/api/v1/liveview/';
    this.osdEnabled = this.controller.settings.getOsd() != 'hide';
    this.uiOverlayBase = urlOverlay;
    /* plus-lighter is the exact additive blend; older engines fall back to
       screen, which is slightly brighter over mid-tones but still readable. */
    var addBlend = (window.CSS && CSS.supports &&
                    CSS.supports('mix-blend-mode', 'plus-lighter')) ? 'plus-lighter' : 'screen';

    if (!$('#nx300-mjpeg-style').length) {
        $('<style id="nx300-mjpeg-style"></style>').text(
            /* isolation keeps the blends against the picture, not the page behind it */
            '.viewfinder{isolation:isolate}' +
            '.viewfinder .nx300-mjpeg{position:relative;z-index:1;display:block;' +
            'width:100%;height:auto;pointer-events:none}' +
            '.viewfinder .nx300-ui{position:absolute;z-index:2;top:0;left:0;' +
            'width:100%;height:auto;pointer-events:none;display:none}' +
            '.viewfinder .nx300-ui-mask{mix-blend-mode:multiply}' +
            '.viewfinder .nx300-ui-rgb{mix-blend-mode:' + addBlend + '}' +
            /* mix-blend-mode:screen makes black contribute nothing, so the OSD
               canvas stops painting an opaque black sheet over the picture
               while its white text and icons still show. This works whether the
               camera sends transparent or opaque-black background pixels. */
            /* software AF box: above the UI layers, below the OSD touch canvas */
            '.viewfinder .nx300-af{position:absolute;z-index:3;top:0;left:0;' +
            'width:100%;height:auto;pointer-events:none}' +
            '.viewfinder .osd{position:absolute;z-index:4;top:0;left:0;' +
            'width:100%;height:auto;mix-blend-mode:screen}'
        ).appendTo('head');
    }

    /* Never hide the element: hiding it makes the viewfinder flash between the
       bare background and the picture. A changed URL is required here: assigning
       the identical src can be treated as a no-op, leaving a kicked stream black. */
    this.mjpegImg = $('<img alt="" />')
        .addClass('nx300-mjpeg')
        .on('error', function () {
            var el = this;
            setTimeout(function () {
                el.src = urlPlain + '&reconnect=' + Date.now();
            }, 800);
        })
        .attr('src', urlPlain);
    this.canvasContainer.append(this.mjpegImg);

    /* Both start hidden: showing rgb before its mask lands would flash the UI
       over un-darkened video for a frame. Both are canvases now: the incremental
       protocol draws per-rectangle patches into them. */
    this.uiMask = $('<canvas width="800" height="480"></canvas>')
        .addClass('nx300-ui nx300-ui-mask');
    this.uiMaskCtx = this.uiMask[0].getContext('2d');
    this.uiRgb = $('<canvas width="800" height="480"></canvas>')
        .addClass('nx300-ui nx300-ui-rgb');
    this.uiRgbCtx = this.uiRgb[0].getContext('2d');
    this.canvasContainer.append(this.uiMask, this.uiRgb);

    /* Software AF box: the camera draws its focus frame in the display
       controller, so it never reaches any readable buffer. The AF point is
       at 0x4df694/0x4df698 (exposed as af_x/af_y by /api/v1/params). */
    this.afCanvas = $('<canvas width="800" height="480"></canvas>')
        .addClass('nx300-af');
    this.afCtx = this.afCanvas[0].getContext('2d');
    this.canvasContainer.append(this.afCanvas);
    if (!this.osdEnabled) this.afCanvas.hide();
    this.startAfOverlay();

    if (this.osdEnabled) {
        this.uiPaused = false;
        this.startUiOverlay(urlOverlay);
    } else {
        /* Saved OSD:OFF — do not connect ui_stream or show the UI layers. */
        this.uiPaused = true;
    }
    return true;
}

/* Software AF box, drawn in 800x480 preview coordinates.
   nx300_view.py calibrated the AF-space to preview mapping on hardware:
       AF_x = 0.9092 * canvas_x - 9.9
       AF_y = 0.9487 * canvas_y - 36.3
   Only "Select AF" (af_area 0) or "AF point" (touch_af 2) have a fixed box;
   face detection / tracking AF draw moving boxes, so skip those.
   The box matches nx300_view.py: 56x42, four corner brackets + centre cross,
   white with a dark outline, green for ~1.2 s after a focus click. */
ViewFinder.prototype.startAfOverlay = function () {
    var self = this;
    var AF_BOX_W = 56, AF_BOX_H = 42;
    var AF_POLL_MS = 200;
    var destroyed = false;
    var timer = null;
    var focusUntil = 0;
    var focusTimer = null;
    var lastParams = null;

    function afToCanvasX(ax) { return (ax + 9.9) / 0.9092; }
    function afToCanvasY(ay) { return (ay + 36.3) / 0.9487; }

    function clearBox() {
        self.afCtx.clearRect(0, 0, 800, 480);
    }

    function drawBox(params) {
        clearBox();
        if (!self.osdEnabled) return;
        if (!params) return;
        if (params.af_area !== 0 && params.touch_af !== 2) return;
        var ax = params.af_x, ay = params.af_y;
        if (typeof ax !== 'number' || typeof ay !== 'number') return;
        if (ax < 0 || ay < 0) return;
        var cx = afToCanvasX(ax);
        var cy = afToCanvasY(ay);
        if (cx < 0 || cx > 800 || cy < 0 || cy > 480) return;

        var ctx = self.afCtx;
        var w = AF_BOX_W / 2, h = AF_BOX_H / 2;
        var color = (Date.now() < focusUntil) ? '#00E676' : '#FFFFFF';
        var corners = [[-1, -1], [1, -1], [-1, 1], [1, 1]];
        var layers = [['#000000', 3], [color, 1]];
        var i, j, sx, sy, x0, y0;
        ctx.lineCap = 'butt';
        for (j = 0; j < layers.length; j++) {
            ctx.strokeStyle = layers[j][0];
            ctx.lineWidth = layers[j][1];
            ctx.beginPath();
            for (i = 0; i < corners.length; i++) {
                sx = corners[i][0];
                sy = corners[i][1];
                x0 = cx + sx * w;
                y0 = cy + sy * h;
                ctx.moveTo(x0, y0);
                ctx.lineTo(x0 - sx * 14, y0);
                ctx.moveTo(x0, y0);
                ctx.lineTo(x0, y0 - sy * 11);
            }
            ctx.moveTo(cx - 4, cy);
            ctx.lineTo(cx + 4, cy);
            ctx.moveTo(cx, cy - 3);
            ctx.lineTo(cx, cy + 3);
            ctx.stroke();
        }
    }

    function schedule(delay) {
        if (destroyed) return;
        timer = setTimeout(poll, delay);
    }

    function viewfinderVisible() {
        var controller = self.controller;
        if (!controller || controller.destroyed) return false;
        if (!self.canvasContainer || !self.canvasContainer[0] ||
            !document.body.contains(self.canvasContainer[0])) return false;
        if (document.hidden) return false;
        if (self.panel && self.panel.isCollapsed && self.panel.isCollapsed()) return false;
        if (typeof app !== 'undefined' && app.getActiveTab) {
            var tab = app.getActiveTab();
            if (tab && tab != '#controller') return false;
        }
        return true;
    }

    function poll() {
        timer = null;
        if (destroyed) return;
        if (!self.osdEnabled || !viewfinderVisible()) {
            clearBox();
            schedule(AF_POLL_MS);
            return;
        }
        $.ajax({
            url: self.controller.createUrl('/api/v1/params'),
            dataType: 'json',
            timeout: 1500,
            success: function (data) {
                if (destroyed) return;
                lastParams = data;
                drawBox(data);
                schedule(AF_POLL_MS);
            },
            error: function () {
                if (destroyed) return;
                lastParams = null;
                clearBox();
                schedule(AF_POLL_MS);
            }
        });
    }

    this.flashAfFocus = function () {
        focusUntil = Date.now() + 1200;
        if (lastParams) drawBox(lastParams);
        if (focusTimer) clearTimeout(focusTimer);
        focusTimer = setTimeout(function () {
            focusTimer = null;
            focusUntil = 0;
            if (!destroyed && lastParams) drawBox(lastParams);
        }, 1200);
    };

    this.stopAfOverlay = function () {
        destroyed = true;
        if (timer) clearTimeout(timer);
        if (focusTimer) clearTimeout(focusTimer);
        timer = focusTimer = null;
        clearBox();
    };

    poll();
};

/* UI overlay images, fetched only when the UI may have changed:
   - probe   /ui_ver answers before anything is enabled; if the UI daemon (:8082)
             is not up, nothing changes and the OSD polling keeps carrying the UI
   - version polled every 500 ms; a bump means "UI changed, refetch now"
   - input   keys and touches go to the :80 daemon, which :8082 cannot see, so
             the page watches those requests itself and refetches 40 ms after the
             last one completes (after injection, with only a short redraw settle)
   - fallback every 2 s, for UI the camera changes on its own (histogram,
             exposure readouts)

   /ui_pair returns the RGB JPEG and a lossless PackBits alpha plane in one
   response. This guarantees both layers come from the same capture and avoids
   a second JPEG encode plus a second network round trip. */
ViewFinder.prototype.startUiOverlay = function (base) {
    var self = this;
    var host = document.location.hostname;
    var ns = '.nx300ui' + (ViewFinder.uiSeq = (ViewFinder.uiSeq || 0) + 1);
    var stopped = false;
    var legacy = false;

    var lastVersion = null;
    var pollTimer = null;
    var periodicTimer = null;
    var inputTimer = null;
    var busy = false;
    var pending = false;
    var pendingForce = false;

    /* Incremental (NXP2) state. seq is the last sequence number we fully applied;
       0xFFFFFFFF asks the daemon for a full snapshot. */
    var seq = 0xFFFFFFFF;
    var patchTimer = null;
    var patchBusy = false;
    var boostUntil = 0;
    var POLL_IDLE_MS = 80;     /* ~12 Hz when idle */
    var POLL_BOOST_MS = 30;    /* ~33 Hz for 2.5 s after any input */

    var overlayActive = false;
    var streamActive = false;
    var streamAbort = null;
    var rbuf = new Uint8Array(0);
    var frameQueue = [];
    var applying = false;
    var streamFails = 0;
    var streamGotFrame = false;

    function activateOverlay() {
        if (overlayActive) return;
        overlayActive = true;
        /* The UI now comes from the overlay layers, so stop the OSD polling —
           that polling is the expensive part. The canvas stays for touch. */
        self.controller.osd.streamHasUi = true;
        self.controller.osd.stop();
        self.controller.osd.clear();
    }

    function getBuffer(url, cb) {
        var xhr = new XMLHttpRequest();
        xhr.open('GET', url, true);
        xhr.responseType = 'arraybuffer';
        xhr.onload = function () {
            cb(xhr.status === 200 ? xhr.response : null);
        };
        xhr.onerror = function () { cb(null); };
        xhr.send();
    }

    function decodeAlpha(bytes, w, h) {
        var expected = w * h;
        var out = new Uint8ClampedArray(expected * 4);
        var src = 0, dst = 0;
        while (dst < expected) {
            var control = bytes[src++];
            var count, i, v;
            if (control < 128) {
                count = control + 1;
                for (i = 0; i < count; i++) {
                    v = 255 - bytes[src++];
                    var p = (dst++) * 4;
                    out[p] = out[p + 1] = out[p + 2] = v;
                    out[p + 3] = 255;
                }
            } else {
                count = (control & 127) + 1;
                v = 255 - bytes[src++];
                for (i = 0; i < count; i++) {
                    var p = (dst++) * 4;
                    out[p] = out[p + 1] = out[p + 2] = v;
                    out[p + 3] = 255;
                }
            }
        }
        return out;
    }

    /* ---- incremental protocol (NXP2) ----
       "NXP2" | seq:u32 | flags:u32 | nrects:u16 | rsv:u16
       per rect: x,y,w,h:u16 | jpeg_len:u32 | alpha_len:u32 | jpeg | alpha(RLM)
       seq is compared by the daemon; sending an old seq returns either the
       accumulated patch set or one full-screen rect. */
    function applyNxp2(buf, cb) {
        var bytes = new Uint8Array(buf);
        var view = new DataView(buf);
        if (bytes.length < 16 || bytes[0] !== 78 || bytes[1] !== 88 ||
            bytes[2] !== 80 || bytes[3] !== 50) throw 0;
        var newSeq = view.getUint32(4, true);
        var nrects = view.getUint16(12, true);
        var off = 16;
        var patches = [];
        var i, k;

        for (i = 0; i < nrects; i++) {
            if (off + 16 > bytes.length) throw 0;
            var x = view.getUint16(off, true);
            var y = view.getUint16(off + 2, true);
            var w = view.getUint16(off + 4, true);
            var h = view.getUint16(off + 6, true);
            var jlen = view.getUint32(off + 8, true);
            var alen = view.getUint32(off + 12, true);
            off += 16;
            if (off + jlen + alen > bytes.length) throw 0;
            var mask = new ImageData(new Uint8ClampedArray(decodeAlpha(
                bytes.subarray(off + jlen, off + jlen + alen), w, h)), w, h);
            var blob = new Blob([bytes.subarray(off, off + jlen)], {type: 'image/jpeg'});
            off += jlen + alen;
            patches.push({x: x, y: y, mask: mask, blob: blob});
        }
        if (!patches.length) {
            seq = newSeq;
            activateOverlay();
            cb();
            return;
        }
        var remaining = patches.length;
        var failed = false;
        function onImage() {
            remaining--;
            if (remaining > 0) return;
            if (failed || stopped || !self.osdEnabled) {
                for (k = 0; k < patches.length; k++) {
                    if (patches[k].url) URL.revokeObjectURL(patches[k].url);
                }
                cb();
                return;
            }
            /* Draw mask and rgb in the same tick so the layers never disagree. */
            for (k = 0; k < patches.length; k++) {
                var pt = patches[k];
                self.uiMaskCtx.putImageData(pt.mask, pt.x, pt.y);
                self.uiRgbCtx.drawImage(pt.img, pt.x, pt.y);
                URL.revokeObjectURL(pt.url);
            }
            self.uiRgb.show();
            self.uiMask.show();
            seq = newSeq;
            activateOverlay();
            cb();
        }
        for (k = 0; k < patches.length; k++) {
            (function (pt) {
                var img = new Image();
                pt.url = URL.createObjectURL(pt.blob);
                pt.img = img;
                img.onload = onImage;
                img.onerror = function () { failed = true; onImage(); };
                img.src = pt.url;
            })(patches[k]);
        }
    }

    function schedulePatch(delay) {
        if (stopped || legacy) return;
        if (patchTimer) clearTimeout(patchTimer);
        var d = (delay !== undefined) ? delay
            : ((Date.now() < boostUntil) ? POLL_BOOST_MS : POLL_IDLE_MS);
        patchTimer = setTimeout(pollPatch, d);
    }

    function pollPatch() {
        if (stopped || legacy || patchBusy) return;
        patchTimer = null;
        patchBusy = true;
        var xhr = new XMLHttpRequest();
        xhr.open('GET', base + 'ui_poll?seq=' + seq + '&q=80&t=' + Date.now(), true);
        xhr.responseType = 'arraybuffer';
        xhr.timeout = 2500;
        xhr.onload = function () {
            patchBusy = false;
            if (stopped || legacy) return;
            if (xhr.status === 200) {
                try {
                    applyNxp2(xhr.response, function () { schedulePatch(); });
                } catch (e) {
                    schedulePatch(200);
                }
                return;
            }
            if (xhr.status === 404) {
                startLegacy();      /* old daemon: no ui_poll */
                return;
            }
            schedulePatch(500);
        };
        xhr.onerror = xhr.ontimeout = function () {
            patchBusy = false;
            if (!stopped && !legacy) schedulePatch(500);
        };
        xhr.send();
    }

    function startPatchLoop() {
        legacy = false;
        activateOverlay();
        pollPatch();
    }

    /* ---- long-lived push stream (ui_stream) ----
       Same NXP2 frames as ui_poll, but one connection stays open and the daemon
       pushes changes as soon as it sees them (no per-poll HTTP round trip). */
    function pumpFrames() {
        if (applying || !frameQueue.length || stopped) return;
        applying = true;
        var frame = frameQueue.shift();
        try {
            applyNxp2(frame, function () {
                applying = false;
                if (!stopped) pumpFrames();
            });
        } catch (e) {
            applying = false;
            if (!stopped) pumpFrames();
        }
    }

    function onStreamData(chunk) {
        var nb = new Uint8Array(rbuf.length + chunk.length);
        nb.set(rbuf, 0);
        nb.set(chunk, rbuf.length);
        rbuf = nb;
        for (;;) {
            if (rbuf.length < 16) break;
            if (rbuf[0] !== 78 || rbuf[1] !== 88 || rbuf[2] !== 80 || rbuf[3] !== 50) {
                rbuf = new Uint8Array(0);   /* desync: drop and let reconnect resend */
                break;
            }
            var dv = new DataView(rbuf.buffer, rbuf.byteOffset, rbuf.length);
            var nrects = dv.getUint16(12, true);
            var off = 16, ok = true, i;
            for (i = 0; i < nrects; i++) {
                if (off + 16 > rbuf.length) { ok = false; break; }
                var jl = dv.getUint32(off + 8, true);
                var al = dv.getUint32(off + 12, true);
                off += 16 + jl + al;
                if (off > rbuf.length) { ok = false; break; }
            }
            if (!ok) break;
            var frame = rbuf.buffer.slice(rbuf.byteOffset, rbuf.byteOffset + off);
            rbuf = rbuf.subarray(off);
            if (rbuf.length === 0) rbuf = new Uint8Array(0);
            streamGotFrame = true;
            streamFails = 0;
            frameQueue.push(frame);
            pumpFrames();
        }
    }

    function streamEnded() {
        if (stopped || legacy) return;
        streamActive = false;
        streamAbort = null;
        streamFails++;
        if (streamFails >= 3 && !streamGotFrame) {
            /* The daemon answered but never sent a frame: fall back to polling. */
            startPollingProbe();
            return;
        }
        setTimeout(function () {
            if (!stopped && !legacy && !streamActive) startStream();
        }, 1000);
    }

    function startStream() {
        if (stopped || legacy || streamActive) return;
        if (typeof fetch !== 'function' || !window.ReadableStream) {
            startPollingProbe();
            return;
        }
        var ctrl = (typeof AbortController === 'function') ? new AbortController() : null;
        streamAbort = ctrl;
        streamActive = true;
        fetch(base + 'ui_stream?q=80&t=' + Date.now(), {
            cache: 'no-store',
            signal: ctrl ? ctrl.signal : undefined
        }).then(function (res) {
            if (stopped) return;
            if (res.status === 404) {
                streamActive = false;
                startLegacy();
                return;
            }
            if (!res.ok || !res.body || !res.body.getReader) {
                streamEnded();
                return;
            }
            var reader = res.body.getReader();
            function readLoop() {
                reader.read().then(function (r) {
                    if (stopped) return;
                    if (r.done) { streamEnded(); return; }
                    try {
                        onStreamData(r.value);
                    } catch (e) {
                        streamEnded();
                        return;
                    }
                    readLoop();
                }, function () { streamEnded(); });
            }
            readLoop();
        }, function () { streamEnded(); });
    }

    /* ---- legacy protocol (full ui_pair snapshot + ui_ver polling) ---- */
    function loadPair(force, done) {
        if (busy) {
            pending = true;
            pendingForce = pendingForce || force;
            if (done) done();
            return;
        }
        busy = true;
        function finish() {
            busy = false;
            if (done) done();
            if (pending && !stopped) {
                pending = false;
                var again = pendingForce;
                pendingForce = false;
                loadPair(again);
            }
        }
        var stamp = Date.now();
        var refresh = force ? '&refresh=1' : '';
        getBuffer(base + 'ui_pair?q=80&ui_ms=' + (force ? 0 : 2000) + refresh + '&t=' + stamp, function (buf) {
            if (!buf || stopped) {
                finish();
                return;
            }
            try {
                var bytes = new Uint8Array(buf);
                var view = new DataView(buf);
                if (bytes[0] !== 78 || bytes[1] !== 88 || bytes[2] !== 80 || bytes[3] !== 49) throw 0;
                var jpegLen = view.getUint32(4, true);
                var alphaLen = view.getUint32(8, true);
                var w = view.getUint16(12, true);
                var h = view.getUint16(14, true);
                if (16 + jpegLen + alphaLen !== bytes.length) throw 0;
                var mask = new ImageData(new Uint8ClampedArray(decodeAlpha(
                    bytes.subarray(16 + jpegLen), w, h)), w, h);
                self.uiMaskCtx.putImageData(mask, 0, 0);
                var image = new Blob([bytes.subarray(16, 16 + jpegLen)], {type: 'image/jpeg'});
                var url = URL.createObjectURL(image);
                var img = new Image();
                img.onload = function () {
                    if (!stopped && self.osdEnabled) {
                        self.uiRgbCtx.drawImage(img, 0, 0);
                        self.uiRgb.show();
                        self.uiMask.show();
                    }
                    URL.revokeObjectURL(url);
                    finish();
                };
                img.onerror = function () {
                    URL.revokeObjectURL(url);
                    finish();
                };
                img.src = url;
            } catch (e) {
                /* A partial/old response must not replace the last good overlay. */
                finish();
            }
        });
    }

    function pollVersion() {
        pollTimer = setTimeout(function () {
            if (stopped) return;
            $.ajax({
                url: base + 'ui_ver?t=' + Date.now(),
                dataType: 'text',
                timeout: 2000,
                success: function (text) {
                    if (stopped) return;
                    var v = parseInt(text, 10);
                    if (!isNaN(v)) {
                        if (lastVersion !== null && v !== lastVersion) {
                            loadPair(true);
                        }
                        lastVersion = v;
                    }
                    pollVersion();
                },
                error: function () { if (!stopped) pollVersion(); }
            });
        }, 500);
    }

    function startLegacy() {
        if (legacy || stopped) return;
        legacy = true;
        if (patchTimer) { clearTimeout(patchTimer); patchTimer = null; }
        $.ajax({
            url: base + 'ui_ver?t=' + Date.now(),
            dataType: 'text',
            timeout: 3000,
            success: function (text) {
                if (stopped) return;
                var v = parseInt(text, 10);
                if (isNaN(v)) return;   /* not the UI daemon: leave the OSD polling alone */
                lastVersion = v;
                self.controller.osd.streamHasUi = true;
                self.controller.osd.stop();
                self.controller.osd.clear();
                loadPair(true, function () {
                    if (stopped) return;
                    periodicTimer = setInterval(function () { loadPair(false); }, 2000);
                    pollVersion();
                });
            }
        });
    }

    $(document).on('ajaxComplete' + ns, function (e, xhr, settings) {
        var url = settings && settings.url;
        /* the trailing '?' leaves inject_keep_alive out: it is a 25 s heartbeat */
        if (!url || url.indexOf(host + '/api/v1/input/inject?') < 0) return;
        if (legacy) {
            if (inputTimer) clearTimeout(inputTimer);
            inputTimer = setTimeout(function () { inputTimer = null; loadPair(true); }, 40);
        } else if (streamActive) {
            /* ask the daemon to scan at ~28 Hz for 2.5 s */
            try {
                var b = new XMLHttpRequest();
                b.open('GET', base + 'ui_boost?t=' + Date.now(), true);
                b.send();
            } catch (e) { /* ignore */ }
        } else if (!stopped) {
            boostUntil = Date.now() + 2500;
            if (patchTimer) { clearTimeout(patchTimer); patchTimer = null; }
            if (!patchBusy) pollPatch();
        }
    });

    this.stopUiOverlay = function () {
        stopped = true;
        if (streamAbort) {
            try { streamAbort.abort(); } catch (e) { /* ignore */ }
            streamAbort = null;
        }
        streamActive = false;
        rbuf = new Uint8Array(0);
        frameQueue = [];
        if (pollTimer) clearTimeout(pollTimer);
        if (periodicTimer) clearInterval(periodicTimer);
        if (inputTimer) clearTimeout(inputTimer);
        if (patchTimer) clearTimeout(patchTimer);
        pollTimer = periodicTimer = inputTimer = patchTimer = null;
        $(document).off('ajaxComplete' + ns);
    };

    /* Polling fallback when fetch streaming is unavailable: probe ui_poll once;
       while probing, leave OSD polling untouched so a missing :8082 falls back. */
    function startPollingProbe() {
        if (stopped) return;
        var xhr = new XMLHttpRequest();
        xhr.open('GET', base + 'ui_poll?seq=4294967295&q=80&t=' + Date.now(), true);
        xhr.responseType = 'arraybuffer';
        xhr.timeout = 4000;
        xhr.onload = function () {
            if (stopped) return;
            if (xhr.status === 200) {
                try {
                    applyNxp2(xhr.response, function () {
                        if (!stopped) startPatchLoop();
                    });
                } catch (e) {
                    setTimeout(startPollingProbe, 2000);
                }
            } else if (xhr.status === 404) {
                startLegacy();
            } else {
                setTimeout(startPollingProbe, 2000);
            }
        };
        xhr.onerror = xhr.ontimeout = function () {
            if (!stopped) setTimeout(startPollingProbe, 2000);
        };
        xhr.send();
    }

    startStream();
};

ViewFinder.prototype.destroy = function () {
    if (this.stopAfOverlay) {
        this.stopAfOverlay();
    }
    if (this.stopUiOverlay) {
        this.stopUiOverlay();
    }
    this.screenSelect.selectpicker('destroy');
    this.shutterSelect.selectpicker('destroy');
    this.quickSelect.selectpicker('destroy');
    this.driveSelect.selectpicker('destroy');
    this.panel.target.remove();
}
