/**
 * ============================================================
 *  拾光集 · 模组（MOD）模块界面
 * ------------------------------------------------------------
 *  · 左栏：我的游戏库（有源的排前面；无源的折叠）
 *  · 右栏：浏览 / 已安装 / 下载 / 冲突 / 本地管理
 *  · 数据：游戏库走 games:*（只读），模组走 mods:*
 *  · 不再使用 <webview>（C 版没有这个元素），外链一律系统浏览器
 * ============================================================ */
(function () {
  'use strict';

  const { el, clear } = window.util;
  const { uiSpan } = window.ICON;

  const SRC_LABEL = { thunderstore: 'Thunderstore', smods: 'Smods 快照' };
  const TAB_LABEL = { browse: '浏览', installed: '已安装', downloads: '下载', conflicts: '冲突', local: '本地管理' };

  const fmtBytes = (n) => {
    n = Number(n) || 0;
    if (n < 1024) return n + ' B';
    if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB';
    if (n < 1024 * 1024 * 1024) return (n / 1024 / 1024).toFixed(1) + ' MB';
    return (n / 1024 / 1024 / 1024).toFixed(2) + ' GB';
  };
  const fmtNum = (n) => {
    n = Number(n) || 0;
    if (n >= 1e8) return (n / 1e8).toFixed(1) + ' 亿';
    if (n >= 1e4) return (n / 1e4).toFixed(1) + ' 万';
    return String(n);
  };
  const timeAgo = (ms) => {
    if (!ms) return '';
    const d = Date.now() - Number(ms);
    if (d < 0) return '刚刚';
    if (d < 60e3) return '刚刚';
    if (d < 3600e3) return Math.floor(d / 60e3) + ' 分钟前';
    if (d < 86400e3) return Math.floor(d / 3600e3) + ' 小时前';
    if (d < 30 * 86400e3) return Math.floor(d / 86400e3) + ' 天前';
    return new Date(Number(ms)).toLocaleDateString();
  };

  const ModsView = {
    root: null,
    sideEl: null,
    mainEl: null,
    games: [],
    meta: {},
    currentId: '',
    tab: 'browse',
    source: '',
    catalog: { items: [], total: 0, page: 1, pageSize: 40, synced: false, totalAll: 0 },
    categories: [],
    q: '',
    cat: '',
    sort: 'downloads',
    loaded: false,
    installed: { items: [], counts: {} },
    conflicts: null,
    syncState: null,
    settings: {},
    _seq: 0,
    _tabSeq: 0,
    _poll: null,
    _offs: [],
    _syncTimer: null,
    _catReq: 0,

    async mount(container) {
      this.root = container;
      container.innerHTML = '';
      const wrap = el('div', { class: 'games mods2' });
      this.sideEl = el('aside', { class: 'gside' });
      this.mainEl = el('section', { class: 'gmain' });
      wrap.appendChild(this.sideEl);
      wrap.appendChild(this.mainEl);
      container.appendChild(wrap);

      const m = /^#\/mods\/(.+)$/.exec(String(location.hash || ''));
      this.pendingId = m ? decodeURIComponent(m[1]) : '';
      this.tab = 'browse';
      this.q = ''; this.cat = ''; this.sort = 'downloads';
      this.source = '';
      this._bindEvents();
      this._alive = true;
      await this.reload();
      return this;
    },

    detach() {
      this._alive = false;
      for (const off of this._offs) { try { off(); } catch { /* ignore */ } }
      this._offs = [];
      if (this._poll) { clearInterval(this._poll); this._poll = null; }
      if (this._syncTimer) { clearInterval(this._syncTimer); this._syncTimer = null; }
    },

    _bindEvents() {
      this._offs.push(API.on('mod:mods:installed', (p) => {
        if (!this._alive) return;
        if (!p || p.gameId !== this.currentId) return;
        this.installed = null;
        this.conflicts = null;
        this.loadInstalled();
        if (this.tab === 'conflicts') this.loadConflicts();
      }));
      this._offs.push(API.on('mod:mods:queue', (p) => {
        if (!this._alive) return;
        if (this.tab === 'downloads') this.loadQueue();
        if (p && p.state === 'done' && p.gameId === this.currentId) {
          this.installed = null;
          setTimeout(() => this.loadInstalled(), 300);
        }
      }));
      this._offs.push(API.on('mod:mods:sync', (p) => {
        if (!this._alive) return;
        if (!p || p.gameId !== this.currentId) return;
        this.syncState = p;
        if (p.phase === 'done') {
          this.loaded = false;
          this.loadCatalog({ force: true });
        } else if (p.phase === 'error') {
          this.renderMain();
          window.Shell.toast('同步失败：' + (p.error || '未知错误'), 'err');
        }
      }));
    },

    /* ============================================================
       游戏列表
       ============================================================ */
    async reload() {
      const seq = ++this._seq;
      let games = [], meta = { games: {} };
      try {
        [games, meta] = await Promise.all([
          API.raw.games.list({ scope: 'normal' }).catch(() => []),
          API.raw.mods.gamesMeta().catch(() => ({ games: {} }))
        ]);
      } catch (e) {
        games = []; meta = { games: {} };
      }
      if (seq !== this._seq) return;
      this.games = Array.isArray(games) ? games : [];
      this.meta = (meta && meta.games) || {};
      this.settings = (meta && meta.settings) || {};
      if (!this.games.length) { this.currentId = ''; this.renderSide(); this.renderMain(); return; }

      const want = String(this.pendingId || this.currentId || '');
      this.pendingId = '';
      const hit = this.games.find((g) => String(g.id) === want);
      const withSrc = this.games.filter((g) => this.sourcesOf(g.id).length);
      this.currentId = hit ? hit.id : (withSrc[0] ? withSrc[0].id : this.games[0].id);
      this.renderSide();
      this.renderMain();
    },

    sourcesOf(id) {
      const m = this.meta[id];
      return (m && Array.isArray(m.sources)) ? m.sources : [];
    },

    gameOf(id) {
      return this.games.find((g) => String(g.id) === String(id)) || null;
    },

    /** 库优先：有源 → 最近游玩；无源 → 折叠 */
    groups() {
      const withSrc = [], noSrc = [];
      for (const g of this.games) {
        const m = this.meta[g.id] || {};
        if ((m.sources || []).length) withSrc.push(g); else noSrc.push(g);
      }
      const score = (g) => Number(g.lastPlayed || 0) * 1e6 + Number(g.playTime || 0);
      withSrc.sort((a, b) => score(b) - score(a));
      noSrc.sort((a, b) => String(a.name || '').localeCompare(String(b.name || ''), 'zh-CN'));
      return { withSrc, noSrc };
    },

    renderSide() {
      const side = clear(this.sideEl);
      const prev = this.sideEl.querySelector('.gside-list');
      const keepTop = prev ? prev.scrollTop : 0;

      side.appendChild(el('div', { class: 'mods-side-head' },
        el('button', { class: 'back-btn', title: '回主界面', onclick: () => window.Shell.go('#/') },
          uiSpan('back'), '返回'),
        el('h2', { text: '模组' }),
        el('button', { class: 'btn btn-sm btn-ghost', style: { marginLeft: 'auto' }, title: '去游戏库管理游戏',
          onclick: () => window.Shell.go('#/games') }, '游戏库')));

      side.appendChild(el('div', { class: 'gside-search' },
        el('div', { class: 'field' }, uiSpan('search'),
          el('input', { type: 'text', placeholder: '搜索游戏…', value: this.kw || '',
            oninput: (e) => { this.kw = e.target.value; this.drawList(listBox); } }))));

      const listBox = el('div', { class: 'gside-list' });
      side.appendChild(listBox);
      this.drawList(listBox);
      if (keepTop) listBox.scrollTop = keepTop;
    },

    drawList(listBox) {
      clear(listBox);
      const kw = String(this.kw || '').trim().toLowerCase();
      const { withSrc, noSrc } = this.groups();
      const filter = (arr) => kw ? arr.filter((g) => String(g.name || '').toLowerCase().includes(kw)) : arr;

      const drawGroup = (title, arr, collapsed) => {
        if (!arr.length) return;
        const head = el('div', { class: 'mods2-group' + (collapsed ? ' off' : ''),
          onclick: () => { head.classList.toggle('off'); box.hidden = head.classList.contains('off'); } },
          el('span', { class: 't', text: title }), el('span', { class: 'n', text: String(arr.length) }));
        const box = el('div', { class: 'mods2-group-body' });
        box.hidden = !!collapsed;
        listBox.appendChild(head);
        listBox.appendChild(box);
        for (const g of arr) {
          const m = this.meta[g.id] || {};
          const srcs = m.sources || [];
          const cat = m.catalog || {};
          const cnt = Object.values(cat).reduce((a, c) => a + (Number(c.count) || 0), 0);
          const inst = m.installed || {};
          const cf = m.conflicts || {};
          const badges = [];
          if (srcs.length) badges.push(SRC_LABEL[srcs[0].id] || srcs[0].label || srcs[0].id);
          if (cnt) badges.push(cnt + ' 个');
          if (inst.managed) badges.push('已装 ' + inst.managed);
          box.appendChild(el('div', {
            class: 'glist-item' + (String(g.id) === String(this.currentId) ? ' on' : ''),
            dataset: { gid: String(g.id) }, title: g.name, onclick: () => this.open(g.id)
          },
            el('div', { class: 'glist-thumb' },
              this.coverImg(g, () => el('span', { class: 'text-dim', text: '🎮' }))),
            el('div', { class: 'glist-main' },
              el('div', { class: 'glist-name' }, el('span', { class: 't', text: g.name }),
                (cf.block || cf.warn) ? el('span', { class: 'chip ' + (cf.block ? 'danger' : 'warn'),
                  style: { padding: '0 5px', height: '16px', fontSize: '.9em' },
                  text: cf.block ? '冲突' : '警告' }) : null),
              el('div', { class: 'glist-sub' },
                el('span', { text: badges.length ? badges.join(' · ') : (g.platformName || '本地') })))));
        }
      };

      drawGroup('我的游戏 · 有模组源', filter(withSrc), false);
      drawGroup('暂无模组源', filter(noSrc), true);
      if (!filter(withSrc).length && !filter(noSrc).length) {
        listBox.appendChild(el('div', { class: 'empty', style: { minHeight: '90px' } },
          el('p', { class: 'text-dim', text: kw ? '没有匹配的游戏' : '游戏库里还没有游戏' })));
      }
    },

    open(id) {
      if (String(id) === String(this.currentId) && this.loaded) {
        for (const n of this.sideEl.querySelectorAll('.glist-item[data-gid]'))
          n.classList.toggle('on', n.dataset.gid === String(id));
        return;
      }
      this.currentId = id;
      this.tab = 'browse';
      this.loaded = false;
      this.catalog = { items: [], total: 0, page: 1, pageSize: 40, synced: false, totalAll: 0 };
      this.categories = [];
      this.installed = null;
      this.conflicts = null;
      this.q = ''; this.cat = ''; this.sort = 'downloads';
      this.source = '';
      for (const n of this.sideEl.querySelectorAll('.glist-item[data-gid]'))
        n.classList.toggle('on', n.dataset.gid === String(id));
      const h = '#/mods/' + encodeURIComponent(id);
      if (location.hash !== h) history.replaceState(null, '', h);
      this.renderMain();
    },

    coverImg(g, placeholder) {
      if (window.GamesView && typeof window.GamesView.coverImg === 'function') {
        try { return window.GamesView.coverImg(g, { placeholder }); } catch { /* ignore */ }
      }
      const src = g.coverLocal || g.cover || '';
      if (!src) return placeholder ? placeholder() : el('span', { text: '🎮' });
      return el('img', { src, alt: g.name || '', loading: 'lazy', onerror: () => { /* ignore */ } });
    },

    /* ============================================================
       右侧主体
       ============================================================ */
    renderMain() {
      const main = clear(this.mainEl);
      const g = this.gameOf(this.currentId);
      if (!g) {
        main.appendChild(el('div', { class: 'empty', style: { marginTop: '40px' } },
          el('p', { class: 'text-dim', text: '游戏库里还没有游戏。先去游戏模块扫描或添加一款。' }),
          el('button', { class: 'btn btn-primary', onclick: () => window.Shell.go('#/games') }, '去游戏模块')));
        return;
      }
      const m = this.meta[g.id] || {};
      const srcs = m.sources || [];
      if (!this.source || !srcs.some((s) => s.id === this.source)) this.source = srcs[0] ? srcs[0].id : '';

      /* 头部 */
      const head = el('div', { class: 'mods-head' },
        el('div', { class: 'mods-head-cover' }, this.coverImg(g, () => el('span', { class: 'ph-ic', text: '🎮' }))),
        el('div', { class: 'mods-head-main' },
          el('h2', { class: 'mods-head-title', text: g.name }),
          el('p', { class: 'mods-head-sub', text: this.headSub(g, m, srcs) })));
      head.appendChild(el('div', { class: 'mods2-head-ops' },
        srcs.length ? el('button', { class: 'btn btn-sm', title: '再绑定一个源', onclick: () => this.bindDialog() }, uiSpan('plus'), '绑定源') : null,
        el('button', { class: 'btn btn-sm', title: '重新读取游戏与模组状态', onclick: () => this.reload() }, uiSpan('refresh'), '刷新')));
      main.appendChild(head);

      /* 源 + 目录行 */
      const bar = el('div', { class: 'mods2-srcbar' });
      if (srcs.length) {
        for (const s of srcs) {
          bar.appendChild(el('span', {
            class: 'chip' + (s.id === this.source ? ' on' : ''),
            title: s.key ? ('源：' + s.key) : '未绑定具体条目',
            onclick: () => { if (this.source !== s.id) { this.source = s.id; this.loaded = false; this.renderMain(); } }
          }, SRC_LABEL[s.id] || s.label || s.id));
        }
      }
      const target = m.target || {};
      bar.appendChild(el('span', { class: 'grow' }));
      bar.appendChild(el('span', { class: 'text-dim mono ellipsis', style: { maxWidth: '52%' },
        title: target.dir || '', text: target.dir ? ('MOD 目录：' + target.dir) : '未设置 MOD 目录' }));
      if (target.dir) {
        bar.appendChild(el('button', { class: 'btn btn-sm btn-ghost', onclick: () => API.raw.shell.openPath(target.dir).catch((e) => window.Shell.toast(e.message, 'err')) }, '打开'));
        bar.appendChild(el('button', { class: 'btn btn-sm btn-ghost', onclick: async () => {
          try {
            const d = await API.raw.dialog.pickFolder();
            if (!d) return;
            await API.raw.games.setModDir(this.currentId, d);
            window.Shell.toast('MOD 目录已更新', 'ok');
            await this.reload();
          } catch (e) { window.Shell.toast(e.message, 'err'); }
        } }, '改目录'));
      } else {
        bar.appendChild(el('button', { class: 'btn btn-sm', onclick: () => this.fixTarget() }, '采用建议目录'));
      }
      main.appendChild(bar);

      /* 页签 */
      const tabs = el('div', { class: 'mods2-tabs' });
      for (const key of Object.keys(TAB_LABEL)) {
        tabs.appendChild(el('button', {
          class: 'mods2-tab' + (this.tab === key ? ' on' : ''),
          onclick: () => { if (this.tab !== key) { this.tab = key; this.renderMain(); } }
        }, TAB_LABEL[key],
          key === 'conflicts' && this.conflictCount() ? el('span', { class: 'badge', text: String(this.conflictCount()) }) : null));
      }
      main.appendChild(tabs);

      const body = el('div', { class: 'mods2-body' });
      main.appendChild(body);
      this.renderTab(body, g, m, srcs);
    },

    headSub(g, m, srcs) {
      const bits = [];
      if (g.platformName) bits.push(g.platformName);
      if (srcs.length) bits.push(srcs.length + ' 个源');
      const inst = m.installed || {};
      if (inst.managed || inst.unmanaged) bits.push('已装 ' + ((inst.managed || 0) + (inst.unmanaged || 0)));
      bits.push(g.installed === false ? '游戏未安装' : '库内游戏');
      return bits.join(' · ');
    },

    conflictCount() {
      const c = (this.conflicts && this.conflicts.summary) || (this.meta[this.currentId] || {}).conflicts || {};
      return (Number(c.block) || 0) + (Number(c.warn) || 0);
    },

    async fixTarget() {
      try {
        await API.raw.games.useSuggestedModDir(this.currentId);
        window.Shell.toast('已创建并使用建议的 MOD 目录', 'ok');
        await this.reload();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    async renderTab(body, g, m, srcs) {
      const seq = ++this._tabSeq;
      if (this.tab === 'browse') return this.renderBrowse(body, g, m, srcs, seq);
      if (this.tab === 'installed') return this.renderInstalled(body, g, seq);
      if (this.tab === 'downloads') return this.renderDownloads(body, g, seq);
      if (this.tab === 'conflicts') return this.renderConflicts(body, g, seq);
      if (this.tab === 'local') return this.renderLocal(body, g, seq);
    },

    /* ============================================================
       浏览
       ============================================================ */
    async renderBrowse(body, g, m, srcs, seq) {
      if (!srcs.length) {
        body.appendChild(this.bindEmpty(g));
        return;
      }
      const source = this.source;
      const key = (srcs.find((s) => s.id === source) || {}).key;
      const meta = (m.catalog || {})[source] || {};
      if (!this.categories.length) await this.loadCategories();
      if (seq !== this._tabSeq) return;

      const toolbar = el('div', { class: 'mods2-toolbar' });
      const search = el('div', { class: 'field', style: { maxWidth: '260px' } }, uiSpan('search'),
        el('input', { type: 'text', placeholder: '搜索模组…', value: this.q,
          oninput: (e) => { this.q = e.target.value; if (this._qTimer) clearTimeout(this._qTimer); this._qTimer = setTimeout(() => { this.catalog.page = 1; this.loadCatalog(); }, 250); } }));
      const catSel = el('select', { class: 'inp', style: { maxWidth: '150px' },
        onchange: (e) => { this.cat = e.target.value; this.loaded = false; this.loadCatalog(); } },
        el('option', { value: '', text: '全部分类' }),
        ...(this.categories || []).map((c) => el('option', { value: c.key, text: c.label + ' (' + c.count + ')' })));
      const sortSel = el('select', { class: 'inp', style: { maxWidth: '130px' },
        onchange: (e) => { this.sort = e.target.value; this.loaded = false; this.loadCatalog(); } },
        el('option', { value: 'downloads', text: '按热度' }),
        el('option', { value: 'updated', text: '最近更新' }),
        el('option', { value: 'name', text: '名称' }),
        el('option', { value: 'size', text: '大小' }));
      sortSel.value = this.sort;
      toolbar.appendChild(search); toolbar.appendChild(catSel); toolbar.appendChild(sortSel);
      toolbar.appendChild(el('span', { class: 'grow' }));
      toolbar.appendChild(el('button', { class: 'btn btn-sm', title: '重新从源同步目录',
        onclick: () => this.syncNow() }, uiSpan('refresh'), '同步目录'));
      body.appendChild(toolbar);

      const grid = el('div', { class: 'mods2-grid' });
      const foot = el('div', { class: 'mods2-foot' });
      body.appendChild(grid); body.appendChild(foot);

      const paint = () => {
        if (seq !== this._tabSeq) return;
        this._paintBrowse = paint;
        clear(grid); clear(foot);
        const items = this.catalog.items || [];
        if (!this.catalog.synced) {
          grid.appendChild(el('div', { class: 'empty', style: { minHeight: '180px', gridColumn: '1/-1' } },
            el('div', { class: 'big', text: '🌐' }),
            el('h3', { text: meta.count ? '还没有读取目录' : '这个源还没有同步' }),
            el('p', { class: 'text-dim', text: meta.count
              ? ('本地有 ' + meta.count + ' 个包，点「同步目录」刷新。')
              : '首次使用需要从源拉取一次目录；之后可以离线浏览。' }),
            el('button', { class: 'btn btn-primary', onclick: () => this.syncNow() },
              uiSpan('refresh'), meta.count ? '同步目录' : '拉取目录')));
          return;
        }
        if (!items.length) {
          grid.appendChild(el('div', { class: 'empty', style: { minHeight: '160px', gridColumn: '1/-1' } },
            el('div', { class: 'big', text: '🧩' }),
            el('h3', { text: this.q || this.cat ? '没有匹配的模组' : '这个源还没有模组' }),
            el('p', { class: 'text-dim', text: this.q || this.cat ? '换个关键词或清空分类试试。' : '换一个源，或稍后再同步。' })));
          return;
        }
        const installedIds = new Set(((this.installed && this.installed.items) || []).map((x) => x.packageId));
        for (const p of items) grid.appendChild(this.modCard(g, p, installedIds));
        foot.appendChild(el('span', { class: 'text-dim',
          text: '共 ' + this.catalog.total + ' 个' + (this.catalog.totalAll && this.catalog.totalAll !== this.catalog.total ? '（目录 ' + this.catalog.totalAll + '）' : '') }));
        const page = Number(this.catalog.page) || 1;
        const size = Number(this.catalog.pageSize) || 40;
        const more = page * size < this.catalog.total;
        if (more) foot.appendChild(el('button', { class: 'btn btn-sm', onclick: async () => {
          this.catalog.page = page + 1;
          const r = await API.raw.mods.list(this.listArgs()).catch(() => null);
          if (r) { this.catalog.items = (this.catalog.items || []).concat(r.items || []); paint(); }
        } }, '加载更多'));
        if (this.syncState && this.syncState.phase && this.syncState.phase !== 'done' && this.syncState.phase !== 'error') {
          foot.appendChild(el('span', { class: 'chip warn', text: '同步中：' + this.syncState.phase }));
        }
      };

      if (!this.installed || !this.installed.items) this.loadInstalled();
      if (!this.loaded) {
        this.loaded = true;
        await this.loadCatalog();
      }
      paint();
    },

    listArgs(extra) {
      return Object.assign({
        gameId: this.currentId, source: this.source, q: this.q, category: this.cat,
        sort: this.sort, page: this.catalog.page || 1, pageSize: 40,
        includeNsfw: false, includeDeprecated: true
      }, extra || {});
    },

    async loadCatalog(opts) {
      const gid = this.currentId;
      const seq = this._tabSeq;
      const req = ++this._catReq;
      if (opts && opts.force) this.catalog.page = 1;
      try {
        const r = await API.raw.mods.list(this.listArgs());
        if (req !== this._catReq || gid !== this.currentId || seq !== this._tabSeq) return;
        this.catalog = {
          items: (r && r.items) || [], total: (r && r.total) || 0,
          page: (r && r.page) || 1, pageSize: (r && r.pageSize) || 40,
          synced: !!(r && r.synced), totalAll: (r && r.catalogCount) || 0
        };
      } catch (e) {
        this.catalog = { items: [], total: 0, page: 1, pageSize: 40, synced: false, totalAll: 0 };
        window.Shell.toast(e.message, 'err');
      }
      /* 只重画当前 tab 的列表区（不重建工具条，避免搜索框失焦） */
      if (this.tab === 'browse' && typeof this._paintBrowse === 'function') this._paintBrowse();
    },

    async loadCategories() {
      const gid = this.currentId;
      try {
        const list = await API.raw.mods.categories({ gameId: gid, source: this.source });
        if (gid !== this.currentId) return;
        this.categories = Array.isArray(list) ? list : [];
      } catch { this.categories = []; }
    },

    async syncNow() {
      const srcs = this.sourcesOf(this.currentId);
      const src = srcs.find((s) => s.id === this.source);
      if (!src) return;
      if (src.id === 'smods') { this.importSmods(); return; }
      try {
        this.syncState = { phase: 'queued' };
        this.renderMain();
        await API.raw.mods.sync({ gameId: this.currentId, source: src.id, force: true });
        if (this._syncTimer) clearInterval(this._syncTimer);
        this._syncTimer = setInterval(async () => {
          try {
            const st = await API.raw.mods.syncStatus({ gameId: this.currentId, source: src.id });
            this.syncState = st;
            if (st && !st.active) {
              clearInterval(this._syncTimer); this._syncTimer = null;
              if (st.phase === 'error') window.Shell.toast('同步失败：' + (st.error || ''), 'err');
              else {
                window.Shell.toast('目录已更新（' + (st.count || 0) + ' 个包）', 'ok');
                this.loaded = false;
                this.categories = [];
                await this.loadCategories();
                await this.loadCatalog({ force: true });
              }
            }
          } catch { /* ignore */ }
        }, 800);
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    modCard(g, p, installedIds) {
      const installed = installedIds.has(p.packageId);
      const icon = (p.icon && (p.icon.local || p.icon.remote)) || (p.latest && p.latest.icon) || '';
      const size = (p.latest && p.latest.fileSize) || p.fileSize || 0;
      const badges = el('div', { class: 'modcard-badges' });
      badges.appendChild(el('span', { class: 'chip', text: SRC_LABEL[p.source] || '模组' }));
      if (installed) badges.appendChild(el('span', { class: 'chip accent', text: '已装' }));
      if (p.nsfw) badges.appendChild(el('span', { class: 'chip danger', text: 'NSFW' }));
      if (p.deprecated) badges.appendChild(el('span', { class: 'chip warn', text: '已弃用' }));
      const card = el('div', { class: 'modcard' },
        el('div', { class: 'modcard-ic' }, icon
          ? el('img', { src: icon, alt: '', loading: 'lazy', onerror: (e) => { e.target.remove(); } })
          : el('span', { text: '🧩' })),
        el('div', { class: 'modcard-main' },
          el('div', { class: 'modcard-name', title: p.name || '', text: p.name || p.packageId }),
          el('div', { class: 'modcard-owner', text: p.owner || '' }),
          el('div', { class: 'modcard-desc', title: p.description || '', text: p.description || '' }),
          badges,
          el('div', { class: 'modcard-meta' },
            el('span', { text: 'v' + (p.latestVersion || '—') }),
            el('span', { text: fmtNum(p.downloads) + ' 下载' }),
            el('span', { text: fmtBytes(size) }))),
        el('div', { class: 'modcard-ops' },
          el('button', { class: 'btn btn-sm', onclick: () => this.showDetail(g, p) }, '详情'),
          p.source === 'smods'
            ? el('button', { class: 'btn btn-sm btn-primary', onclick: () => this.openSource(p) }, '来源页')
            : el('button', { class: 'btn btn-sm btn-primary', onclick: () => this.installFlow(p) }, installed ? '重装' : '安装')));
      return card;
    },

    openSource(p) {
      const u = p.pageUrl || '';
      if (!u) return;
      API.raw.mods.openUrl({ url: u }).catch((e) => window.Shell.toast(e.message, 'err'));
    },

    async showDetail(g, item) {
      let d = item;
      try { d = await API.raw.mods.detail({ gameId: g.id, source: this.source, packageId: item.packageId }); }
      catch (e) { window.Shell.toast(e.message, 'err'); return; }
      const body = el('div', { class: 'mods2-detail' });
      const top = el('div', { class: 'mods2-detail-top' });
      const icon = (d.icon && (d.icon.local || d.icon.remote)) || '';
      if (icon) top.appendChild(el('img', { class: 'mods2-detail-ic', src: icon, alt: '' }));
      top.appendChild(el('div', {},
        el('h3', { style: { margin: '0 0 4px' }, text: d.name || d.packageId }),
        el('p', { class: 'text-dim', style: { margin: 0 }, text: (d.owner || '') + ' · ' + (SRC_LABEL[d.source] || d.source || '') }),
        el('p', { class: 'text-dim', style: { margin: '6px 0 0', fontSize: '.86em' },
          text: '最新 v' + (d.latestVersion || '—') + ' · ' + fmtNum(d.downloads) + ' 下载' })));
      body.appendChild(top);
      if (d.description) body.appendChild(el('p', { class: 'mods2-desc', text: d.description }));

      let ver = d.latestVersion || '';
      const vers = Array.isArray(d.versions) ? d.versions : [];
      if (vers.length) {
        const sel = el('select', { class: 'inp', style: { maxWidth: '220px' },
          onchange: (e) => { ver = e.target.value; } },
          ...vers.map((v) => el('option', { value: v.version, text: 'v' + v.version + (v.dateCreated ? ' · ' + String(v.dateCreated).slice(0, 10) : '') })));
        sel.value = ver;
        body.appendChild(el('div', { class: 'row' }, el('span', { class: 'label', text: '版本' }), sel));
      }
      const deps = (d.versions && d.versions.find((v) => v.version === ver) || {}).dependencies || d.requires || [];
      if (deps.length) {
        body.appendChild(el('div', { class: 'row' },
          el('span', { class: 'label', text: '依赖' }),
          el('span', { class: 'grow text-dim', text: deps.join('、') })));
      }

      const chk = d.check || null;
      if (chk) {
        body.appendChild(el('h4', { style: { margin: '14px 0 6px' }, text: '安装前检查' }));
        body.appendChild(this.findingsBox(chk));
      }

      const acts = el('div', { class: 'row wrap', style: { marginTop: '12px' } });
      acts.appendChild(el('button', { class: 'btn btn-sm', onclick: () => { window.Shell.closeModal(); this.openSource(d); } }, uiSpan('link'), '打开来源页'));
      if (d.source !== 'smods') {
        acts.appendChild(el('button', { class: 'btn btn-sm btn-primary', onclick: () => { window.Shell.closeModal(); this.installFlow(d, ver); } }, uiSpan('download'), '下载并安装'));
        acts.appendChild(el('button', { class: 'btn btn-sm', onclick: () => { window.Shell.closeModal(); this.installFlow(d, ver, 'folder'); } }, '只下载'));
      }
      body.appendChild(acts);
      window.Shell.modal({ title: '模组详情', body, okText: '关闭', cancelText: null, wide: true });
    },

    findingsBox(chk) {
      const box = el('div', { class: 'mods2-findings' });
      const s = chk.summary || {};
      const cov = chk.coverage || {};
      box.appendChild(el('div', { class: 'row wrap' },
        el('span', { class: 'chip' + (s.block ? ' danger' : ''), text: '阻断 ' + (s.block || 0) }),
        el('span', { class: 'chip' + (s.warn ? ' warn' : ''), text: '警告 ' + (s.warn || 0) }),
        el('span', { class: 'chip', text: '提示 ' + (s.info || 0) })));
      const fs = chk.findings || [];
      if (!fs.length) {
        box.appendChild(el('p', { class: 'text-dim', style: { margin: '8px 0 0' }, text: '没有发现冲突。' }));
      } else {
        for (const f of fs) {
          box.appendChild(el('div', { class: 'mods2-finding ' + (f.severity || 'info') },
            el('div', { class: 'ft' }, el('span', { class: 'chip ' + (f.severity === 'block' ? 'danger' : (f.severity === 'warn' ? 'warn' : '')),
              text: f.severity === 'block' ? '阻断' : (f.severity === 'warn' ? '警告' : '提示') }),
              el('b', { text: f.title || f.code })),
            el('p', { class: 'text-dim', text: f.detail || '' }),
            f.suggestion ? el('p', { class: 'hint', text: '建议：' + f.suggestion }) : null));
        }
      }
      if (cov.checks) {
        box.appendChild(el('p', { class: 'hint', style: { marginTop: '8px' },
          text: '已检查：' + cov.checks.join('、') + (cov.skipped && cov.skipped.length
            ? '；未检查：' + cov.skipped.map((x) => x.check).join('、') : '') }));
      }
      return box;
    },

    async installFlow(p, version, mode) {
      if (!p || !p.packageId) return;
      if (p.source === 'smods') { this.openSource(p); return; }
      const wantMode = mode || 'install';
      let chk = null;
      try {
        chk = await API.raw.mods.checkInstall({
          gameId: this.currentId, source: this.source, packageId: p.packageId,
          version: version || p.latestVersion || ''
        });
      } catch (e) { window.Shell.toast(e.message, 'err'); return; }

      if (chk && chk.needTarget && wantMode === 'install') {
        window.Shell.confirm({
          title: '还没有 MOD 目录',
          message: '这款游戏还没有可用的 MOD 目录。要现在采用建议目录吗？',
          detail: chk.suggest ? ('建议：' + chk.suggest) : '',
          okText: '采用建议目录'
        }).then(async (yes) => {
          if (!yes) return;
          try {
            await API.raw.games.useSuggestedModDir(this.currentId);
            await this.reload();
            this.installFlow(p, version, mode);
          } catch (e) { window.Shell.toast(e.message, 'err'); }
        });
        return;
      }

      const s = (chk && chk.summary) || {};
      if (s.block && wantMode === 'install') {
        const body = el('div');
        body.appendChild(el('p', { text: '这个模组现在不能直接安装，先处理下面的问题：' }));
        body.appendChild(this.findingsBox(chk));
        window.Shell.modal({
          title: '安装被拦住了', body, okText: '只下载', cancelText: '取消',
          onOk: () => this.startDownload(p, version, 'folder')
        });
        return;
      }
      if (s.warn) {
        const ok = await window.Shell.confirm({
          title: '有警告，仍然继续？',
          message: '检测到 ' + s.warn + ' 条警告，可能影响游戏或其它模组。',
          detail: (chk.findings || []).map((f) => f.title).slice(0, 4).join('\n')
        });
        if (!ok) return;
      }
      this.startDownload(p, version, wantMode);
    },

    async startDownload(p, version, mode) {
      try {
        const r = await API.raw.mods.download({
          gameId: this.currentId, source: this.source, packageId: p.packageId,
          version: version || p.latestVersion || '', mode: mode || 'install', confirmed: 1
        });
        window.Shell.toast(mode === 'folder' ? '已加入下载队列（只下载）' : '已加入下载队列', 'ok');
        this.tab = 'downloads';
        this.renderMain();
        if (this._poll) clearInterval(this._poll);
        this._poll = setInterval(() => { if (this.tab === 'downloads') this.loadQueue(); }, 1000);
        if (r && r.taskId) this.loadQueue();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    /* ============================================================
       已安装
       ============================================================ */
    async loadInstalled() {
      const gid = this.currentId;
      try {
        const r = await API.raw.mods.installed({ gameId: gid });
        if (gid !== this.currentId) return;
        if (this.currentId) this.installed = { items: (r && r.items) || [], counts: (r && r.counts) || {} };
      } catch (e) { this.installed = { items: [], counts: {} }; }
      if (this.tab === 'installed' || this.tab === 'browse') {
        const body = this.mainEl.querySelector('.mods2-body');
        if (body) { clear(body); this.renderTab(body, this.gameOf(this.currentId), this.meta[this.currentId] || {}, this.sourcesOf(this.currentId)); }
      }
    },

    renderInstalled(body, g, seq) {
      if (!this.installed || !this.installed.items) { this.loadInstalled(); body.appendChild(el('div', { class: 'spinner' })); return; }
      const items = this.installed.items || [];
      const c = this.installed.counts || {};
      const toolbar = el('div', { class: 'mods2-toolbar' },
        el('span', { class: 'chip', text: '共 ' + (c.total || 0) }),
        el('span', { class: 'chip accent', text: '已启用 ' + (c.enabled || 0) }),
        el('span', { class: 'chip', text: '有清单 ' + (c.managed || 0) }),
        el('span', { class: 'chip', text: '本地旧项 ' + (c.unmanaged || 0) }),
        el('span', { class: 'grow' }),
        el('button', { class: 'btn btn-sm', onclick: () => this.pickImport() }, uiSpan('plus'), '导入安装包'),
        el('button', { class: 'btn btn-sm', onclick: () => { this.installed = null; this.loadInstalled(); } }, uiSpan('refresh'), '刷新'));
      body.appendChild(toolbar);
      if (!items.length) {
        body.appendChild(el('div', { class: 'empty', style: { minHeight: '150px' } },
          el('div', { class: 'big', text: '📦' }), el('h3', { text: '还没有已安装的模组' }),
          el('p', { class: 'text-dim', text: '从「浏览」里装一个，或把压缩包拖进「导入安装包」。' })));
        return;
      }
      const list = el('div', { class: 'mods2-list' });
      for (const it of items) {
        const name = it.packageId || it.packageName || '未命名';
        const ops = el('div', { class: 'row wrap' });
        if (it.unmanaged) {
          ops.appendChild(el('span', { class: 'chip warn', text: '无安装清单' }));
          ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => API.raw.shell.openPath(it.path).catch((e) => window.Shell.toast(e.message, 'err')) }, '打开目录'));
        } else {
          if (it.toggleable) ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => this.toggleItem(it) }, it.enabled ? '停用' : '启用'));
          ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => API.raw.shell.revealPath(it.path).catch((e) => window.Shell.toast(e.message, 'err')) }, '定位'));
          ops.appendChild(el('button', { class: 'btn btn-sm btn-danger', onclick: () => this.uninstallItem(it) }, '卸载'));
        }
        list.appendChild(el('div', { class: 'mods2-row' },
          el('div', { class: 'mods2-row-main' },
            el('div', { class: 'mods2-row-title' }, el('b', { text: name }),
              el('span', { class: 'chip ' + (it.enabled ? 'accent' : 'warn'), text: it.enabled ? '启用' : '停用' }),
              it.version ? el('span', { class: 'chip', text: 'v' + it.version }) : null),
            el('div', { class: 'mods2-row-sub text-dim', text: (SRC_LABEL[it.source] || it.source || '本地') + ' · ' + fmtBytes(it.size) + (it.root ? ' · ' + it.root : '') })),
          ops));
      }
      body.appendChild(list);
    },

    async toggleItem(it) {
      try {
        await API.raw.mods.toggle({ gameId: this.currentId, installId: it.installId, on: it.enabled ? 0 : 1 });
        this.installed = null; this.loadInstalled();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    async uninstallItem(it) {
      const ok = await window.Shell.confirm({
        title: '卸载「' + (it.packageId || it.packageName || '') + '」？',
        message: '只会删除安装清单里记录的文件，不会动游戏本体和 config。',
        okText: '卸载'
      });
      if (!ok) return;
      try {
        await API.raw.mods.uninstall({ gameId: this.currentId, installId: it.installId });
        window.Shell.toast('已卸载', 'ok');
        this.installed = null; this.loadInstalled();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    async pickImport() {
      try {
        const r = await API.raw.mods.importArchive({ gameId: this.currentId });
        if (r && r.canceled) return;
        window.Shell.toast('开始导入安装包', 'ok');
        this.tab = 'downloads'; this.renderMain();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    async importSmods() {
      try {
        const r = await API.raw.mods.importSmods({ gameId: this.currentId });
        if (r && r.canceled) return;
        window.Shell.toast('开始导入快照', 'ok');
        if (this._syncTimer) clearInterval(this._syncTimer);
        this._syncTimer = setInterval(async () => {
          try {
            const st = await API.raw.mods.syncStatus({ gameId: this.currentId, source: 'smods' });
            if (st && !st.active) {
              clearInterval(this._syncTimer); this._syncTimer = null;
              if (st.phase === 'error') window.Shell.toast('导入失败：' + (st.error || ''), 'err');
              else { window.Shell.toast('快照已导入（' + (st.count || 0) + ' 条）', 'ok'); this.loaded = false; this.loadCatalog({ force: true }); }
            }
          } catch { /* ignore */ }
        }, 800);
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    /* ============================================================
       下载
       ============================================================ */
    async loadQueue() {
      try {
        const r = await API.raw.mods.queue();
        this.queue = (r && r.tasks) || [];
      } catch { this.queue = []; }
      if (this.tab === 'downloads') {
        const body = this.mainEl.querySelector('.mods2-body');
        if (body) { clear(body); this.renderDownloads(body, this.gameOf(this.currentId), ++this._tabSeq); }
      }
    },

    renderDownloads(body, g, seq) {
      if (!this.queue) { this.loadQueue(); body.appendChild(el('div', { class: 'spinner' })); return; }
      const tasks = (this.queue || []).filter((t) => !t.gameId || t.gameId === this.currentId);
      body.appendChild(el('div', { class: 'mods2-toolbar' },
        el('span', { class: 'chip', text: '任务 ' + tasks.length }),
        el('span', { class: 'grow' }),
        el('button', { class: 'btn btn-sm', onclick: () => this.loadQueue() }, uiSpan('refresh'), '刷新')));
      if (!tasks.length) {
        body.appendChild(el('div', { class: 'empty', style: { minHeight: '150px' } },
          el('div', { class: 'big', text: '⬇️' }), el('h3', { text: '还没有下载任务' }),
          el('p', { class: 'text-dim', text: '去「浏览」里装一个模组。' })));
        return;
      }
      const list = el('div', { class: 'mods2-list' });
      const NAME = {
        queued: '排队中', resolving: '解析中', downloading: '下载中', paused: '已暂停',
        verifying: '校验中', extracting: '解压中', installing: '安装中', done: '完成',
        error: '失败', canceled: '已取消', removed: '已移除'
      };
      for (const t of tasks) {
        const pct = t.total > 0 ? Math.min(100, Math.round(t.received / t.total * 100)) : 0;
        const ops = el('div', { class: 'row wrap' });
        if (t.state === 'downloading' || t.state === 'queued') ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => this.taskAct(t, 'pause') }, '暂停'));
        if (t.state === 'paused') ops.appendChild(el('button', { class: 'btn btn-sm btn-primary', onclick: () => this.taskAct(t, 'resume') }, '继续'));
        if (t.state === 'downloading' || t.state === 'queued' || t.state === 'paused') ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => this.taskAct(t, 'cancel') }, '取消'));
        if (t.state === 'error' || t.state === 'canceled') ops.appendChild(el('button', { class: 'btn btn-sm', onclick: () => this.taskAct(t, 'retry') }, '重试'));
        if (t.state === 'done' || t.state === 'error') ops.appendChild(el('button', { class: 'btn btn-sm btn-ghost', onclick: () => this.taskAct(t, 'remove') }, '移除'));
        list.appendChild(el('div', { class: 'mods2-row' },
          el('div', { class: 'mods2-row-main' },
            el('div', { class: 'mods2-row-title' }, el('b', { text: t.packageId || t.taskId }),
              el('span', { class: 'chip' + (t.state === 'done' ? ' accent' : (t.state === 'error' ? ' danger' : '')), text: NAME[t.state] || t.state })),
            el('div', { class: 'mods2-row-sub text-dim',
              text: (t.mode === 'folder' ? '只下载' : '安装') + ' · ' + (t.version || '') + (t.total ? (' · ' + fmtBytes(t.received) + ' / ' + fmtBytes(t.total)) : '') + (t.error ? (' · ' + t.error) : '') }),
            el('div', { class: 'mods2-progress' }, el('i', { style: { width: pct + '%' } }))),
          ops));
      }
      body.appendChild(list);
    },

    async taskAct(t, action) {
      try {
        await API.raw.mods.queueAction({ taskId: t.taskId, action });
        this.loadQueue();
      } catch (e) { window.Shell.toast(e.message, 'err'); }
    },

    /* ============================================================
       冲突
       ============================================================ */
    async loadConflicts() {
      const gid = this.currentId;
      try {
        const r = await API.raw.mods.conflicts({ gameId: gid });
        if (gid !== this.currentId) return;
        if (this.currentId) this.conflicts = r;
        if (this.meta[this.currentId]) this.meta[this.currentId].conflicts = (r && r.summary) || {};
      } catch (e) { this.conflicts = { error: e.message }; }
      if (this.tab === 'conflicts') {
        const body = this.mainEl.querySelector('.mods2-body');
        if (body) { clear(body); this.renderConflicts(body, this.gameOf(this.currentId), ++this._tabSeq); }
      }
      this.renderSide();
    },

    renderConflicts(body, g, seq) {
      if (!this.conflicts) { this.loadConflicts(); body.appendChild(el('div', { class: 'spinner' })); return; }
      const c = this.conflicts;
      body.appendChild(el('div', { class: 'mods2-toolbar' },
        el('span', { class: 'chip' + ((c.summary || {}).block ? ' danger' : ''), text: '阻断 ' + (((c.summary || {}).block) || 0) }),
        el('span', { class: 'chip' + ((c.summary || {}).warn ? ' warn' : ''), text: '警告 ' + (((c.summary || {}).warn) || 0) }),
        el('span', { class: 'chip', text: '提示 ' + (((c.summary || {}).info) || 0) }),
        el('span', { class: 'grow' }),
        el('button', { class: 'btn btn-sm', onclick: () => { this.conflicts = null; this.loadConflicts(); } }, uiSpan('refresh'), '重新检查'),
        el('button', { class: 'btn btn-sm', onclick: () => this.rulesDialog() }, '规则库')));
      if (c.error) { body.appendChild(el('div', { class: 'card danger-card' }, el('h3', { text: '检查失败' }), el('p', { class: 'hint', text: c.error }))); return; }
      body.appendChild(this.findingsBox(c));
    },

    async rulesDialog() {
      let meta = {};
      try { meta = await API.raw.mods.rules(); } catch { meta = {}; }
      const body = el('div');
      body.appendChild(el('p', { class: 'text-dim', text: '规则库用来补充 Provider 元数据里没有的“不兼容 / 前置”声明。内置为空，导入的规则按版本生效。' }));
      body.appendChild(el('div', { class: 'row wrap' },
        el('span', { class: 'chip', text: '版本 ' + (meta.version || '—') }),
        el('span', { class: 'chip', text: '条数 ' + (meta.count || 0) })));
      body.appendChild(el('div', { class: 'row wrap', style: { marginTop: '12px' } },
        el('button', { class: 'btn btn-sm', onclick: async () => {
          try { const r = await API.raw.mods.rulesImport(); if (!r.canceled) { window.Shell.toast('已导入 ' + r.count + ' 条规则', 'ok'); window.Shell.closeModal(); } }
          catch (e) { window.Shell.toast(e.message, 'err'); }
        } }, '导入规则'),
        el('button', { class: 'btn btn-sm', onclick: async () => {
          try { const r = await API.raw.mods.rulesExport(); if (!r.canceled) window.Shell.toast('已导出', 'ok'); }
          catch (e) { window.Shell.toast(e.message, 'err'); }
        } }, '导出规则'),
        el('button', { class: 'btn btn-sm btn-danger', onclick: async () => {
          const ok = await window.Shell.confirm({ title: '清空规则库？', message: '只会删除你自己导入的规则文件。' });
          if (!ok) return;
          try { await API.raw.mods.rulesReset(); window.Shell.toast('已重置', 'ok'); window.Shell.closeModal(); }
          catch (e) { window.Shell.toast(e.message, 'err'); }
        } }, '重置')));
      window.Shell.modal({ title: '冲突规则库', body, okText: '关闭', cancelText: null });
    },

    /* ============================================================
       本地管理（替代旧的 Nexus 小浏览器面板）
       ============================================================ */
    async renderLocal(body, g, seq) {
      let data = null;
      try { data = await API.raw.games.mods(g.id); } catch (e) { data = { error: e.message, mods: [] }; }
      if (seq !== this._tabSeq) return;
      clear(body);
      if (data.error) {
        body.appendChild(el('div', { class: 'card danger-card' }, el('h3', { text: '读取本地 MOD 失败' }), el('p', { class: 'hint', text: data.error })));
        return;
      }
      const dir = data.dir || '';
      body.appendChild(el('div', { class: 'card mods-dircard' },
        el('h3', { text: '本地 MOD 目录' }),
        el('p', { class: 'hint', text: '启停仍然靠改后缀名 .disabled，不改游戏本体。' }),
        el('div', { class: 'row' }, el('span', { class: 'label', text: '当前目录' }),
          el('span', { class: 'grow mono ellipsis', title: dir, text: dir || '（未确定）' }),
          dir ? el('button', { class: 'btn btn-sm', onclick: () => API.raw.shell.openPath(dir).catch((e) => window.Shell.toast(e.message, 'err')) }, '打开') : null,
          el('button', { class: 'btn btn-sm', onclick: () => this.fixTarget() }, '采用建议目录')),
        el('div', { class: 'row wrap', style: { marginTop: '8px' } },
          el('button', { class: 'btn btn-sm', onclick: () => this.pickImport() }, '导入安装包'),
          el('button', { class: 'btn btn-sm', onclick: () => API.raw.games.openWorkshop(g.id).catch((e) => window.Shell.toast(e.message, 'err')) }, '创意工坊'),
          el('button', { class: 'btn btn-sm', onclick: () => API.raw.games.openStorePage(g.id).catch((e) => window.Shell.toast(e.message, 'err')) }, 'Steam 商店'))));
      const mods = data.mods || [];
      if (!mods.length) {
        body.appendChild(el('div', { class: 'empty', style: { minHeight: '120px' } },
          el('p', { class: 'text-dim', text: '目录里还没有 MOD。' })));
        return;
      }
      const list = el('div', { class: 'mods2-list' });
      for (const it of mods) {
        list.appendChild(el('div', { class: 'mods2-row' },
          el('div', { class: 'mods2-row-main' },
            el('div', { class: 'mods2-row-title' }, el('b', { text: it.name }),
              el('span', { class: 'chip ' + (it.enabled ? 'accent' : 'warn'), text: it.enabled ? '启用' : '停用' }),
              el('span', { class: 'chip', text: it.origin === 'workshop' ? '创意工坊' : '本地' })),
            el('div', { class: 'mods2-row-sub text-dim', text: fmtBytes(it.size) + (it.mtime ? ' · ' + timeAgo(it.mtime) : '') })),
          el('div', { class: 'row wrap' },
            el('button', { class: 'btn btn-sm', onclick: async () => {
              try { await API.raw.games.toggleMod(g.id, it.path); this.installed = null; this.loadLocal(); }
              catch (e) { window.Shell.toast(e.message, 'err'); }
            } }, it.enabled ? '停用' : '启用'),
            el('button', { class: 'btn btn-sm', onclick: () => API.raw.games.revealMod(it.path).catch((e) => window.Shell.toast(e.message, 'err')) }, '定位'))));
      }
      body.appendChild(list);
    },

    loadLocal() {
      if (this.tab !== 'local') return;
      const body = this.mainEl.querySelector('.mods2-body');
      if (body) { clear(body); this.renderLocal(body, this.gameOf(this.currentId), ++this._tabSeq); }
    },

    /* ============================================================
       绑定源
       ============================================================ */
    bindEmpty(g) {
      const box = el('div', { class: 'empty', style: { minHeight: '200px' } },
        el('div', { class: 'big', text: '🔗' }),
        el('h3', { text: '还没有绑定模组源' }),
        el('p', { class: 'text-dim', text: 'Thunderstore 需要填社区标识（例如 lethal-company、valheim）；Smods 用本地快照。' }));
      const input = el('input', { class: 'inp', style: { maxWidth: '260px', margin: '10px auto', display: 'block' },
        placeholder: 'Thunderstore 社区标识' });
      box.appendChild(input);
      box.appendChild(el('button', { class: 'btn btn-primary', onclick: async () => {
        const key = String(input.value || '').trim();
        if (!key) return;
        try {
          await API.raw.mods.bind({ gameId: g.id, source: 'thunderstore', key });
          window.Shell.toast('已绑定', 'ok');
          await this.reload();
        } catch (e) { window.Shell.toast(e.message, 'err'); }
      } }, '绑定 Thunderstore'));
      box.appendChild(el('p', { class: 'hint', text: '也可以从游戏名自动匹配：先点「刷新」；匹配不到再手填。' }));
      return box;
    },

    bindDialog() {
      const srcSel = el('select', { class: 'inp', style: { maxWidth: '180px' } },
        el('option', { value: 'thunderstore', text: 'Thunderstore' }),
        el('option', { value: 'smods', text: 'Smods 快照' }));
      const key = el('input', { class: 'inp', style: { maxWidth: '260px' }, placeholder: '社区标识 / 快照 key' });
      const body = el('div', {},
        el('p', { class: 'text-dim', text: '绑定只改本插件的记录，不会动游戏库。清空 key 再点保存 = 解除绑定。' }),
        el('div', { class: 'row' }, el('span', { class: 'label', text: '源' }), srcSel),
        el('div', { class: 'row' }, el('span', { class: 'label', text: 'key' }), key),
        el('p', { class: 'hint', text: 'Thunderstore 例：lethal-company；Smods 快照的 key 就是游戏 id。' }));
      window.Shell.modal({
        title: '绑定模组源', body, okText: '保存', cancelText: '取消',
        onOk: async () => {
          try {
            await API.raw.mods.bind({ gameId: this.currentId, source: srcSel.value, key: String(key.value || '').trim() });
            window.Shell.toast('已保存', 'ok');
            await this.reload();
          } catch (e) { window.Shell.toast(e.message, 'err'); }
        }
      });
    }
  };

  window.ModsView = ModsView;
})();
