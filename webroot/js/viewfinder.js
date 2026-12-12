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
                } else if (clickedIndex == 4) {
                    self.controller.osd.stop();
                    self.controller.osd.setHide();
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
   separate images that are only refetched when the UI changes:
       mask (255-alpha)  mix-blend-mode:multiply      darkens video by (1-alpha)
       rgb  (premultiplied UI on black)  plus-lighter  adds the UI back
   out = ui + video*(255-a)/255, the same per-pixel result as compositing on the
   camera, but video frames no longer carry the UI.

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
            '.viewfinder .osd{position:absolute;z-index:3;top:0;left:0;' +
            'width:100%;height:auto;mix-blend-mode:screen}'
        ).appendTo('head');
    }

    /* Never hide the element: hiding it makes the viewfinder flash between the
       bare background and the picture. Just reconnect if the stream drops. */
    this.mjpegImg = $('<img alt="" />')
        .addClass('nx300-mjpeg')
        .on('error', function () {
            var el = this;
            setTimeout(function () {
                el.src = urlPlain;
            }, 800);
        })
        .attr('src', urlPlain);
    this.canvasContainer.append(this.mjpegImg);

    /* Both start hidden: showing rgb before its mask lands would flash the UI
       over un-darkened video for a frame. */
    this.uiMask = $('<img alt="" />').addClass('nx300-ui nx300-ui-mask');
    this.uiRgb = $('<img alt="" />').addClass('nx300-ui nx300-ui-rgb');
    this.canvasContainer.append(this.uiMask, this.uiRgb);

    this.startUiOverlay(urlOverlay);
    return true;
}

/* UI overlay images, fetched only when the UI may have changed:
   - probe   /ui_ver answers before anything is enabled; if the UI daemon (:8082)
             is not up, nothing changes and the OSD polling keeps carrying the UI
   - version polled every 500 ms; a bump means "UI changed, refetch now"
   - input   keys and touches go to the :80 daemon, which :8082 cannot see, so
             the page watches those requests itself and refetches 300 ms later
             (long enough for the camera to finish redrawing)
   - fallback every 2 s, for UI the camera changes on its own (histogram,
             exposure readouts) */
ViewFinder.prototype.startUiOverlay = function (base) {
    var self = this;
    var host = document.location.hostname;
    var ns = '.nx300ui' + (ViewFinder.uiSeq = (ViewFinder.uiSeq || 0) + 1);
    var lastVersion = null;
    var pollTimer = null;
    var periodicTimer = null;
    var inputTimer = null;
    var busy = false;

    function getBlob(url, cb) {
        var xhr = new XMLHttpRequest();
        xhr.open('GET', url, true);
        xhr.responseType = 'blob';
        xhr.onload = function () {
            cb(xhr.status === 200 ? xhr.response : null);
        };
        xhr.onerror = function () { cb(null); };
        xhr.send();
    }

    function loadPair(force, done) {
        if (busy) {
            if (done) done();
            return;
        }
        busy = true;
        function finish() {
            busy = false;
            if (done) done();
        }
        /* rgb first: it is the one that may trigger a screen grab. mask follows
           with a huge ui_ms so it reuses that same grab — the two must come from
           one capture or the darkening and the UI would not line up. */
        var stamp = Date.now();
        getBlob(base + 'ui_rgb?q=80&ui_ms=' + (force ? 0 : 2000) + '&t=' + stamp, function (rgb) {
            if (!rgb) {
                finish();
                return;
            }
            getBlob(base + 'ui_mask?q=80&ui_ms=600000&t=' + stamp, function (mask) {
                if (mask) {
                    /* Swapping both sources in one tick keeps them in the same frame. */
                    var a = URL.createObjectURL(rgb);
                    var b = URL.createObjectURL(mask);
                    self.uiRgb.attr('src', a).show();
                    self.uiMask.attr('src', b).show();
                    setTimeout(function () {
                        URL.revokeObjectURL(a);
                        URL.revokeObjectURL(b);
                    }, 1000);
                }
                finish();
            });
        });
    }

    function poll() {
        pollTimer = setTimeout(function () {
            $.ajax({
                url: base + 'ui_ver?t=' + Date.now(),
                dataType: 'text',
                timeout: 2000,
                success: function (text) {
                    var v = parseInt(text, 10);
                    if (!isNaN(v)) {
                        if (lastVersion !== null && v !== lastVersion) {
                            loadPair(true);
                        }
                        lastVersion = v;
                    }
                    poll();
                },
                error: function () { poll(); }
            });
        }, 500);
    }

    $(document).on('ajaxSend' + ns, function (e, xhr, settings) {
        var url = settings && settings.url;
        /* the trailing '?' leaves inject_keep_alive out: it is a 25 s heartbeat */
        if (!url || url.indexOf(host + '/api/v1/input/inject?') < 0) return;
        if (inputTimer) clearTimeout(inputTimer);
        inputTimer = setTimeout(function () {
            inputTimer = null;
            loadPair(true);
        }, 300);
    });

    this.stopUiOverlay = function () {
        if (pollTimer) clearTimeout(pollTimer);
        if (periodicTimer) clearInterval(periodicTimer);
        if (inputTimer) clearTimeout(inputTimer);
        pollTimer = periodicTimer = inputTimer = null;
        $(document).off('ajaxSend' + ns);
    };

    $.ajax({
        url: base + 'ui_ver?t=' + Date.now(),
        dataType: 'text',
        timeout: 3000,
        success: function (text) {
            var v = parseInt(text, 10);
            if (isNaN(v)) return;   /* not the UI daemon: leave the OSD polling alone */
            lastVersion = v;
            /* The UI now comes from the overlay images, so stop the OSD polling —
               that polling is the expensive part. The canvas stays for touch. */
            self.controller.osd.streamHasUi = true;
            self.controller.osd.stop();
            self.controller.osd.clear();
            loadPair(true, function () {
                periodicTimer = setInterval(function () { loadPair(false); }, 2000);
                poll();
            });
        }
    });
}

ViewFinder.prototype.destroy = function () {
    if (this.stopUiOverlay) {
        this.stopUiOverlay();
    }
    this.screenSelect.selectpicker('destroy');
    this.shutterSelect.selectpicker('destroy');
    this.quickSelect.selectpicker('destroy');
    this.driveSelect.selectpicker('destroy');
    this.panel.target.remove();
}
