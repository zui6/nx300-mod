/*
 * looks-client-example.js -- 远程选 LUT 前端调用示例（草稿）
 *
 * 目标后端：NX300 上的旧 8781（service_revision=20261031-fn-evdev）。
 * 旧响应只有：
 *   { native_service, strength_supported, persistent:false, image_verified:false,
 *     operation, root, hook:{ready,root_matches,camera_pid},
 *     looks:[{id,label,table_valid,composed_table_available,selectable}],
 *     selection:{stock,valid,id,generation,strength},
 *     status:{stage,current_camera,selection_matches,forwarded,forwarded_mask,...} }
 * 不含 manage_supported/order_supported/tune_supported/persistence_supported，
 * 也不要依赖它们（新前端/旧后端共存时按可选字段处理）。
 *
 * 注意：
 *  - 只有 hook.ready===true 且 look.selectable===true 时才允许点“应用”；
 *  - 远程 select 只写 /var/run/nx300m-lut-selection；拍照 LUT 等相机下一次
 *    Update（拍一张/进出回放/切换风格）生效，取景 S2 需适配器 watcher 调
 *    sf-loader hot-apply；
 *  - 若后端仍是 hook-unavailable，说明 NX300 LUT hook 未激活或适配器未 enable。
 */
(function (global) {
    'use strict';

    function baseUrl(camHost, port) {
        return 'http://' + (camHost || location.hostname) + ':' + (port || 8781);
    }

    function jsonFetch(url, options) {
        options = options || {};
        options.cache = 'no-store';
        if (options.body && typeof options.body !== 'string') {
            options.body = JSON.stringify(options.body);
            options.headers = Object.assign({ 'Content-Type': 'application/json; charset=utf-8' }, options.headers || {});
        }
        return fetch(url, options).then(function (res) {
            return res.json().catch(function () { return {}; }).then(function (body) {
                if (!res.ok) {
                    var err = new Error(body.error || ('HTTP ' + res.status));
                    err.status = res.status;
                    err.body = body;
                    throw err;
                }
                return body;
            });
        });
    }

    /** GET /api/v1/looks */
    function fetchLooks(base) {
        return jsonFetch(base + '/api/v1/looks').then(function (s) {
            s._ready = !!(s.hook && s.hook.ready === true);
            s._selectable = (s.looks || []).filter(function (l) { return l.selectable === true; });
            return s;
        });
    }

    /** POST /api/v1/looks/select  {id, strength?} */
    function selectLook(base, id, strength) {
        var body = { id: id };
        if (typeof strength === 'number') body.strength = Math.max(0, Math.min(100, Math.round(strength)));
        return jsonFetch(base + '/api/v1/looks/select', { method: 'POST', body: body });
    }

    /** POST /api/v1/looks/stock {}  (恢复原厂) */
    function selectStock(base) {
        return jsonFetch(base + '/api/v1/looks/stock', { method: 'POST', body: {} });
    }

    /** 最小 UI 片段：挂到已有页面上即可（不依赖 jQuery）。 */
    function mountLooksPanel(container, camHost) {
        var base = baseUrl(camHost);
        container.innerHTML =
            '<div class="nx-looks">' +
            '<label>LUT 风格 <select class="nx-looks-select"><option value="">读取中…</option></select></label>' +
            '<label>强度 <input class="nx-looks-strength" type="range" min="0" max="100" step="1" value="100"><output class="nx-looks-strength-val">100%</output></label>' +
            '<button class="nx-looks-apply" type="button">应用</button>' +
            '<button class="nx-looks-stock" type="button">恢复原厂</button>' +
            '<button class="nx-looks-refresh" type="button">刷新状态</button>' +
            '<p class="nx-looks-status" role="status" aria-live="polite"></p>' +
            '</div>';

        var elSelect = container.querySelector('.nx-looks-select');
        var elStrength = container.querySelector('.nx-looks-strength');
        var elStrengthVal = container.querySelector('.nx-looks-strength-val');
        var elApply = container.querySelector('.nx-looks-apply');
        var elStock = container.querySelector('.nx-looks-stock');
        var elRefresh = container.querySelector('.nx-looks-refresh');
        var elStatus = container.querySelector('.nx-looks-status');
        var snapshot = null, busy = false;

        var stages = {
            'hook-unavailable': 'LUT 桥未就绪（hook 未激活或适配器未启用）',
            'invalid-selection': '当前选择无效',
            'staged-awaiting-stock-call': '已写入选择；等待相机下次 Update（拍一张/进出回放）',
            'stock-restore-awaiting-stock-call': '已恢复原厂；等待相机下次 Update',
            'forwarded-to-stock-api': '相机已转发 LUT',
            'stock': '相机当前使用原厂 LUT'
        };

        function update() {
            var r = snapshot && snapshot._ready;
            var look = snapshot && (snapshot.looks || []).filter(function (l) { return l.id === elSelect.value; })[0];
            var allowed = !!(r && look && look.selectable === true);
            elSelect.disabled = busy || !r;
            elStrength.disabled = busy || !r || !allowed || snapshot.strength_supported !== true;
            elApply.disabled = busy || !r || !allowed;
            elStock.disabled = busy || !r;
            elRefresh.disabled = busy;
            elStrengthVal.textContent = elStrength.value + '%';
        }

        function render(res) {
            snapshot = res;
            elSelect.innerHTML = '';
            var ph = document.createElement('option');
            ph.value = '';
            ph.textContent = (res.selection && res.selection.stock) ? '原厂' : '请选择';
            elSelect.appendChild(ph);
            (res.looks || []).forEach(function (l) {
                var o = document.createElement('option');
                o.value = l.id;
                o.textContent = l.label + (l.table_valid ? '' : '（表不可用）');
                o.disabled = l.selectable !== true;
                elSelect.appendChild(o);
            });
            if (res.selection && res.selection.id) elSelect.value = res.selection.id;
            if (res.selection && typeof res.selection.strength === 'number') {
                elStrength.value = res.selection.strength;
            }
            var stage = res.status && res.status.stage;
            var extra = 'hook.ready=' + (res.hook && res.hook.ready) + ', root_matches=' + (res.hook && res.hook.root_matches) +
                ', root=' + (res.root || '?');
            elStatus.textContent = (stages[stage] || ('状态：' + (stage || '未知'))) + '（' + extra + '）';
            update();
        }

        function guard(promise) {
            busy = true; update();
            return promise.then(render, function (e) {
                elStatus.textContent = '失败：' + e.message + '（HTTP ' + (e.status || '?') + '）';
            }).then(function () { busy = false; update(); });
        }

        function refresh() {
            if (busy) return;
            elStatus.textContent = '读取中…';
            guard(fetchLooks(base));
        }

        elSelect.addEventListener('change', update);
        elStrength.addEventListener('input', update);
        elRefresh.addEventListener('click', refresh);
        elApply.addEventListener('click', function () {
            if (elApply.disabled) return;
            var strength = snapshot && snapshot.strength_supported === true ? Number(elStrength.value) : undefined;
            guard(selectLook(base, elSelect.value, strength));
        });
        elStock.addEventListener('click', function () {
            if (elStock.disabled) return;
            guard(selectStock(base));
        });
        refresh();
        return { refresh: refresh, base: base };
    }

    global.NXLooks = {
        fetchLooks: fetchLooks,
        selectLook: selectLook,
        selectStock: selectStock,
        mountLooksPanel: mountLooksPanel
    };
})(typeof window !== 'undefined' ? window : this);
