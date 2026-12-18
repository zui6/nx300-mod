function Osd(controller) {
    this.controller = controller;
    this.mouseDowned = false;
    this.started = false;
    this.hashs = [];
    this.scale = 1.0;
    this.timeout = null;
    this.timeoutInterval = 100;
    this.target = null;
    this.cvs = null;
    this.ctx = null;
    this.touchStartTime = 0;  // 触屏手势:按下时间戳
    this.touchStartX = 0;     // 触屏手势:按下 X
    this.touchStartY = 0;     // 触屏手势:按下 Y
    this.lastTapTime = 0;     // 触屏手势:上次轻点时间
    this.shutterFiring = false; // 快门序列进行中
    this.init();
}

Osd.prototype.init = function () {
    this.target = $('<canvas class="osd"></canvas>');
    this.controller.viewFinder.addOsdCanvas(this.target);
    this.cvs = this.target[0];
    this.ctx = this.cvs.getContext("2d");

    this.onMouseDown();
    this.onMouseMove();
    this.onMouseUp();

    if (this.controller.isNx1() || this.controller.isNx500()) {
        this.cvs.width = 720;
    } else {
        this.cvs.width = 800; // NX300
    }
    this.cvs.height = 480;

    return this;
}

Osd.prototype.onMouseDown = function () {
    var self = this;
    function mouseDown(ev, osd, mouse) {
        ev.preventDefault();
        var parentOffset = osd.parent().offset();
        var pageX;
        var pageY;
        if (mouse) {
            pageX = ev.pageX;
            pageY = ev.pageY;
        } else {
            pageX = ev.originalEvent.touches[0].pageX;
            pageY = ev.originalEvent.touches[0].pageY;
            // 记录触屏手势起点
            self.touchStartTime = Date.now();
            self.touchStartX = pageX;
            self.touchStartY = pageY;
        }
        self.scale = self.cvs.width / self.controller.viewFinder.canvasContainer.width();
        var x = Math.floor((pageX - parentOffset.left) * self.scale);
        var y = Math.floor((pageY - parentOffset.top) * self.scale);
        self.mouseDowned = true;
        self.controller.mouseInput.onMouseMove(x, y);
        self.controller.mouseInput.onMouseDown();
        // 点击对焦后软件对焦框短暂变绿，模拟对焦反馈
        if (self.controller.viewFinder &&
            self.controller.viewFinder.flashAfFocus) {
            self.controller.viewFinder.flashAfFocus();
        }
    }
    this.target.on('mousedown', function (ev) {
        mouseDown(ev, $(this), true);
    });
    this.target.on('touchstart', function (ev) {
        mouseDown(ev, $(this), false);
    });
}

Osd.prototype.onMouseMove = function () {
    var self = this;
    function mouseMove(ev, osd, mouse) {
        ev.preventDefault();
        if (self.mouseDowned == true) {
            var parentOffset = osd.parent().offset();
            var pageX;
            var pageY;
            if (mouse) {
                pageX = ev.pageX;
                pageY = ev.pageY;
            } else {
                pageX = ev.originalEvent.touches[0].pageX;
                pageY = ev.originalEvent.touches[0].pageY;
            }
            var x = Math.floor((pageX - parentOffset.left) * self.scale);
            var y = Math.floor((pageY - parentOffset.top) * self.scale);
            self.controller.mouseInput.onMouseMove(x, y);
        }
    }

    this.target.on('mousemove', function (ev) {
        mouseMove(ev, $(this), true);
    });
    this.target.on('touchmove', function (ev) {
        mouseMove(ev, $(this), false);
    });
}

Osd.prototype.onMouseUp = function () {
    var self = this;
    function mouseUp(ev, mouse) {
        ev.preventDefault();
        self.controller.mouseInput.onMouseUp();
        self.mouseDowned = false;
    }

    this.target.on('mouseup', function (ev) {
        mouseUp(ev, true);
    });
    this.target.on('touchcancel', function (ev) {
        mouseUp(ev, false);
    });
    this.target.on('touchend', function (ev) {
        mouseUp(ev, false);
        self.handleTapGesture(ev);
    });
}

/* ============ 触屏手势:轻点对焦 / 双击拍照 ============ */
/* 手势模式(设置菜单可切换):
 *   off     - 关闭(仅保留拖动对焦点)
 *   focus   - 轻点 = AF 对焦;双击 = 拍照
 *   shutter - 轻点 = 对焦并拍照(双击忽略)
 * 位移超过阈值或按住超过 0.5s 判定为拖动对焦点,不触发轻点。
 */
Osd.prototype.handleTapGesture = function (ev) {
    var self = this;
    if (typeof app === 'undefined' || !app.keyInput) {
        return;
    }
    var gestures = Settings.getTouchGestures();
    if (gestures === 'off') {
        return;
    }
    var t = ev.originalEvent.changedTouches;
    if (!t || t.length === 0) {
        return;
    }
    var now = Date.now();
    var dt = now - self.touchStartTime;
    var dx = t[0].clientX - self.touchStartX;
    var dy = t[0].clientY - self.touchStartY;
    var moved = Math.sqrt(dx * dx + dy * dy);
    if (moved > 14 || dt > 500) {
        // 拖动对焦点或长按,忽略
        return;
    }
    var isDoubleTap = (now - self.lastTapTime) < 300;
    self.lastTapTime = now;

    if (gestures === 'shutter') {
        self.fireShutter();
    } else {
        // focus 模式:轻点对焦,双击拍照
        if (isDoubleTap) {
            self.fireShutter();
        } else {
            self.fireAfFocus();
        }
    }
};

/* AF 对焦(触发相机 AF_ON 按钮) */
Osd.prototype.fireAfFocus = function () {
    app.keyInput.onKey('AF_ON');
};

/* 快门序列:半按对焦 -> 全按拍照 -> 释放 */
Osd.prototype.fireShutter = function () {
    var self = this;
    if (self.shutterFiring) {
        return;
    }
    self.shutterFiring = true;
    app.keyInput.onKeyDown('S1');
    setTimeout(function () {
        app.keyInput.onKeyDown('S2');
    }, 90);
    setTimeout(function () {
        app.keyInput.onKeyUp('S2');
    }, 190);
    setTimeout(function () {
        app.keyInput.onKeyUp('S1');
        self.shutterFiring = false;
    }, 280);
};

function toHex(d) {
    return  ("0000000"+(Number(d).toString(16))).slice(-8)
}

Osd.prototype.clearHashs = function () {
    var numBlocks = 120;
    this.hashs = [];
    for (var i = 0; i < numBlocks; i++) {
        this.hashs.push(0);
    }
}

Osd.prototype.getData = function () {
    var self = this;
    var hashs_str = '';
    for (var i = 0; i < this.hashs.length; i++) {
        hashs_str += toHex(this.hashs[i]);
    }

    function clearOsd() {
        imageData = self.ctx.getImageData(0, 0, self.cvs.width, self.cvs.height);
        buffer = imageData.data;
        for (var i = 0; i < buffer.length; i++) {
            buffer[i] = 0;
        }
        self.ctx.putImageData(imageData, 0, 0);
        self.clearHashs();
    }

    $.ajax({
        url: self.controller.createUrl('/api/v1/osd/get'),
        type: 'POST',
        data: { "hashs" : hashs_str },
        timeout: 3000,
        success: function(str) {
            if (str.length == 0) {
                if (self.timeout != null) {
                    clearTimeout(self.timeout);
                }
                self.timeout = setTimeout(function () {
                    self.getData();
                }, self.timeoutInterval);
                return;
            }

            var data = [];
            var index = 0;
            for (var i = 0; i < str.length; i++) {
                data.push(str.charCodeAt(i));
            }
            var frameWidth  = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
            index += 2;
            var frameHeight = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
            index += 2;
            var blockWidth  = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
            index += 2;
            var blockHeight = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
            index += 2;

            if (self.cvs.width != frameWidth) {
                self.cvs.width = frameWidth;
            }
            if (self.cvs.height != frameHeight) {
                self.cvs.height = frameHeight;
            }

            var imageData = self.ctx.getImageData(0, 0, frameWidth, frameHeight);
            var buffer = imageData.data;

            for (var i = 0; i < frameWidth * frameHeight / blockWidth / blockHeight; i++) {
                var xOffset = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
                index += 2;
                var yOffset = (data[index] & 0xff) << 8 | (data[index+1] & 0xff);
                index += 2;
                var blockIndex = ((yOffset / blockHeight) * (frameWidth / blockWidth))
                                   + (xOffset / blockWidth);
                if (xOffset == 0xffff && yOffset == 0xffff) {
                    // end of blocks
                    break;
                }
                self.hashs[blockIndex] = (data[index  ] & 0xff) << 24 |
                                         (data[index+1] & 0xff) << 16 |
                                         (data[index+2] & 0xff) <<  8 |
                                         (data[index+3] & 0xff);
                index += 4;
                for (var j = 0; j < blockHeight; j++) {
                    for (var k = 0; k < blockWidth; k++) {
                        var bufferIndex = ((yOffset + j) * frameWidth * 4) + ((xOffset + k) * 4);
                        var dataIndex = index + (j * blockWidth * 4) + (k * 4);
                        buffer[bufferIndex + 0] = data[dataIndex + 0] & 0xff;
                        buffer[bufferIndex + 1] = data[dataIndex + 1] & 0xff;
                        buffer[bufferIndex + 2] = data[dataIndex + 2] & 0xff;
                        buffer[bufferIndex + 3] = data[dataIndex + 3] & 0xff;
                    }
                }
                index += blockWidth * blockHeight * 4;
            }
            self.ctx.putImageData(imageData, 0, 0);

            if (self.started) {
                if (self.timeout != null) {
                    clearTimeout(self.timeout);
                }
                self.timeout = setTimeout(function () {
                    self.getData();
                }, self.timeoutInterval);
            } else {
                clearOsd();
            }
        },
        error: function (request, status, error) {
            clearOsd();
            self.started = false;
        }
    });
}

Osd.prototype.start = function () {
    this.controller.settings.setOsd('show');
    if (this.streamHasUi) {
        /* MJPEG 流里已经带相机 UI（服务端合成），再轮询只会白占相机 CPU。
           画布要留着：点按对焦 / 双击拍照都挂在它上面。 */
        this.started = false;
        this.clear();
        return;
    }
    if (!this.controller.viewFinder.panel.isCollapsed()) {
        if (!this.started) {
            this.clearHashs();
            this.started = true;
            this.getData();
        }
    }
}

Osd.prototype.stop = function () {
    this.started = false;
}

/* 把画布清成全透明（UI 已在流里时用；触摸事件仍然有效） */
Osd.prototype.clear = function () {
    this.ctx.clearRect(0, 0, this.cvs.width, this.cvs.height);
}

Osd.prototype.setHide = function () {
    this.controller.settings.setOsd('hide');
}

Osd.prototype.setTimeoutInterval = function (interval) {
    this.timeoutInterval = interval;
}

Osd.prototype.destroy = function () {
    if (self.timeout != null) {
        clearTimeout(self.timeout);
        self.timeout = null;
    }
}
