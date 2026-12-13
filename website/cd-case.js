(() => {
  const assets = new URL('assets/cd-case/', document.currentScript.src);
  const releases = 'https://github.com/khawkins98/sheepstation/releases';
  const designs = {silicon: 'Silicon'};
  class SheepStationCDCase extends HTMLElement {
    connectedCallback() {
      if (this.shadowRoot) return;
      const root = this.attachShadow({mode: 'open'});
      root.innerHTML = `<style>
        :host{display:block;width:100%;font:13px/1.4 Arial,Helvetica,sans-serif;color:#333}
        *{box-sizing:border-box}.viewport{width:100%;aspect-ratio:1.12;min-height:260px;max-height:500px;position:relative;touch-action:pan-y;cursor:grab;isolation:isolate}
        .viewport.dragging{cursor:grabbing}.camera{position:absolute;inset:0;perspective:1400px;display:flex;align-items:center;justify-content:center}
        .case{width:420px;height:375px;flex:none;position:relative;transform-style:preserve-3d}
        .case.settling{transition:transform 480ms cubic-bezier(.22,.61,.36,1)}
        .disc{position:absolute;left:45px;top:22.5px;width:330px;height:330px;transform-style:preserve-3d;transform:translateX(0) rotateZ(-12deg);transition:transform 650ms cubic-bezier(.22,.61,.36,1);pointer-events:none}
        :host([scroll-driven]) .disc{transition:none}
        :host([scroll-driven]) .controls,:host([scroll-driven]) .hint,:host([scroll-driven]) .ground{display:none}
        :host([scroll-driven]) .viewport{overflow:visible;cursor:grab}
        .case-link{display:block;position:absolute;inset:0;color:inherit}
        .disc-underside:after{content:'';position:absolute;inset:0;border-radius:50%;background:conic-gradient(from var(--reflection,0deg),transparent 0deg,#e4ffff70 40deg,transparent 65deg,#f8d6ff80 150deg,transparent 180deg,#fff9 260deg,transparent 290deg);mask:radial-gradient(circle,transparent 0 12%,#000 13% 100%);pointer-events:none}
        .case.ejected .disc{transform:translateX(210px) rotateZ(8deg)}.case.turning .disc{transition-duration:160ms}
        .disc-side{position:absolute;inset:0;backface-visibility:hidden}.disc-side img{display:block;width:100%;height:100%;user-select:none}
        .disc-label{transform:translateZ(1px)}.disc-underside{transform:rotateY(180deg) translateZ(1px)}
        .face{position:absolute;backface-visibility:hidden;background:#fff;border:1px solid #bcbcbc;overflow:hidden}
        .face img{display:block;width:100%;height:100%;pointer-events:none;user-select:none}
        .front,.back{inset:0}.front{transform:translateZ(15px)}.back{transform:rotateY(180deg) translateZ(15px)}
        .left,.right{width:30px;height:375px;top:0}.left{left:-15px;transform:rotateY(-90deg);filter:brightness(.94)}.right{right:-15px;transform:rotateY(90deg);background:linear-gradient(90deg,#eeeeeb 0 34%,transparent 34% 66%,#eeeeeb 66%)}
        .top,.bottom{height:30px;width:420px;left:0;background:#f5f5f2}.top{top:-15px;transform:rotateX(90deg)}.bottom{bottom:-15px;transform:rotateX(-90deg);background:#ddd}
        .ground{position:absolute;width:65%;height:13px;left:18%;bottom:8%;background:#0002;border-radius:50%;filter:blur(12px);pointer-events:none}
        .controls{display:flex;justify-content:center;gap:7px;flex-wrap:wrap;margin-top:10px}.controls button,.cover-link{font:12px Arial,Helvetica,sans-serif;min-height:40px;padding:6px 12px;background:#fff;border:1px solid #b7b7b7;border-radius:3px;color:#333;cursor:pointer;text-decoration:none;display:inline-flex;align-items:center;justify-content:center}
        .hint{margin:8px 0;text-align:center;font-size:11px;color:#666}
        button:focus-visible,a:focus-visible,.viewport:focus-visible{outline:3px solid var(--site-accent);outline-offset:3px}.sr{position:absolute;width:1px;height:1px;padding:0;margin:-1px;overflow:hidden;clip-path:inset(50%)}
        @media(max-width:740px){:host([scroll-driven]) .viewport{height:37svh;min-height:220px;max-height:330px;aspect-ratio:auto}:host([scroll-driven]) .controls,:host([scroll-driven]) .hint{display:none}}
        @media(prefers-reduced-motion:reduce){.disc,.case.settling{transition:none}}
      </style><div class="viewport" tabindex="0" role="group" aria-label="Rotatable SheepStation CD case. Use arrow keys to rotate, or Home to reset."><div class="ground"></div><div class="camera"><div class="case"><div class="face front"><a class="case-link" href="${releases}" aria-label="SheepStation releases"><img alt="SheepStation pre-release CD front cover"></a></div><div class="face back"><a class="case-link" href="${releases}" aria-label="SheepStation releases" tabindex="-1" aria-hidden="true"><img src="${new URL('back.svg', assets)}" alt="CD back cover: features, system requirements, and Internet Explorer 5 SheepSSL screenshot"></a></div><div class="face left"><img src="${new URL('spine.svg', assets)}" alt="SheepStation pre-release spine"></div><div class="face right"></div><div class="face top"></div><div class="face bottom"></div></div></div></div>
      <div class="controls" role="group" aria-label="Case view"><button type="button" data-view="front">Front</button><button type="button" data-view="back">Back</button><button type="button" data-view="reset">Reset</button><a class="cover-link" target="_blank" rel="noopener">Flat cover ↗</a></div><p class="hint">Drag to rotate · Arrow keys to turn</p><span class="sr" aria-live="polite"></span>`;
      const viewport = root.querySelector('.viewport');
      const box = root.querySelector('.case');
      const frontLink = root.querySelector('.front .case-link');
      const backLink = root.querySelector('.back .case-link');
      box.insertAdjacentHTML('afterbegin', `<div class="disc" aria-hidden="true"><div class="disc-side disc-label"><img alt=""></div><div class="disc-side disc-underside"><img src="${new URL('disc-back.svg', assets)}" alt=""></div></div>`);
      root.querySelector('.controls').insertAdjacentHTML('beforeend', '<a class="cover-link disc-link" target="_blank" rel="noopener">Disc label ↗</a>');
      let yaw = 20, pitch = -7, scale = 1, drag = null, vw = 0;
      const scrollDriven = this.hasAttribute('scroll-driven');
      const reducedMotion = matchMedia('(prefers-reduced-motion: reduce)');
      let scrollProgress = 0, discAmount = 0, zoom = 1, panX = 0, panY = 0, moved = false;
      const clamp = value => Math.max(0, Math.min(1, value));
      const smooth = value => {const t = clamp(value); return t * t * (3 - 2 * t);};
      const disc = root.querySelector('.disc');
      const syncFaceFocus = () => {
        // Keep only the visible face tabbable so keyboard users never focus an invisible backface link.
        const norm = ((yaw % 360) + 360) % 360;
        const backVisible = norm > 90 && norm < 270;
        frontLink.tabIndex = backVisible ? -1 : 0;
        frontLink.setAttribute('aria-hidden', String(backVisible));
        backLink.tabIndex = backVisible ? 0 : -1;
        backLink.setAttribute('aria-hidden', String(!backVisible));
      };
      const reveal = () => {
        const amount = reducedMotion.matches ? 1 : .52 * smooth((scrollProgress - .34) / .25) + .48 * smooth((scrollProgress - .72) / .28);
        discAmount = amount;
        disc.style.transform = `translateX(${255 * amount}px) rotateZ(${-12 + 32 * amount}deg)`;
        disc.style.setProperty('--reflection', `${scrollProgress * 280}deg`);
        this.dataset.disc = amount === 0 ? 'in' : amount === 1 ? 'out' : 'opening';
      };
      // Only the download story owns scroll progress. The standalone viewer retains
      // its timed eject, and manual rotation still retracts the disc in either mode.
      this.setScrollProgress = progress => {
        scrollProgress = progress;
        if (drag || box.classList.contains('turning')) return;
        yaw = reducedMotion.matches ? 360 : 180 * smooth(progress / .42) + 180 * smooth((progress - .58) / .36);
        pitch = reducedMotion.matches ? -4 : -5 - 5 * Math.sin(progress * Math.PI * 2);
        // Scale gently into full column width (0.90 -> 1.00) so the case and ejected disc
        // fit cleanly inside the art column without overlapping copy or clipping on the right.
        zoom = reducedMotion.matches ? 1 : .9 + .1 * smooth((progress - .58) / .42);
        reveal(); draw();
      };
      const draw = () => {
        const effectiveScale = scale * zoom;
        let tx = (scrollDriven ? -105 * discAmount : -65) * effectiveScale + panX;
        if (scrollDriven && vw > 0) {
          // Keep the 420px case (+ 15px 3D depth margin) inside the art column's left edge
          // so scroll progress and hover pan never intrude over the adjacent copy column.
          const minTx = 225 * effectiveScale - vw / 2 + 8;
          if (tx < minTx) tx = minTx;
        }
        box.style.transform = `translate(${tx}px,${panY}px) scale(${effectiveScale}) rotateX(${pitch}deg) rotateY(${yaw}deg)`;
        syncFaceFocus();
      };
      // A new gesture cancels the previous return timer. Otherwise an old idle
      // callback could eject the disc in the middle of the next rotation.
      const retract = () => {
        clearTimeout(this.discTimer); clearTimeout(this.turnTimer);
        discAmount = 0;
        disc.style.transform = ''; box.classList.remove('ejected', 'settling'); box.classList.add('turning'); this.dataset.disc = 'in';
      };
      const returnDisc = (delay = 450) => {
        clearTimeout(this.discTimer);
        this.discTimer = setTimeout(() => {
          if (!this.isConnected || drag) return;
          box.classList.remove('turning', 'settling');
          if (scrollDriven) {reveal(); return;}
          box.classList.add('ejected'); this.dataset.disc = 'out';
        }, delay);
      };
      const choose = id => {
        if (!designs[id]) return;
        this.dataset.design = id;
        const source = new URL(`front-${id}.svg`, assets);
        root.querySelector('.front img').src = source;
        root.querySelector('.cover-link').href = source;
        const label = new URL(`disc-${id}.svg`, assets);
        root.querySelector('.disc-label img').src = label;
        root.querySelector('.disc-link').href = label;
      };
      root.querySelectorAll('[data-view]').forEach(button => button.addEventListener('click', () => {
        const view = button.dataset.view;
        retract();
        this.turnTimer = setTimeout(() => {
          const target = view === 'back' ? 200 : view === 'front' ? 0 : 20;
          yaw += ((target - yaw + 180) % 360 + 360) % 360 - 180;
          pitch = view === 'front' ? 0 : -7;
          box.classList.add('settling'); draw(); returnDisc(550);
        }, 170);
        root.querySelector('.sr').textContent = `${view} view`;
      }));
      viewport.addEventListener('pointerdown', event => {
        if (!event.isPrimary || event.button !== 0) return;
        moved = false;
        retract();
        drag = {x: event.clientX, y: event.clientY, yaw, pitch};
        viewport.setPointerCapture(event.pointerId); viewport.classList.add('dragging');
      });
      viewport.addEventListener('pointermove', event => {
        if (!drag) {
          if (scrollDriven && !reducedMotion.matches && scrollProgress > .75 && event.pointerType === 'mouse') {
            const rect = viewport.getBoundingClientRect();
            panX = ((event.clientX - rect.left) / rect.width - .5) * 36;
            panY = ((event.clientY - rect.top) / rect.height - .5) * 24; draw();
          }
          return;
        }
        if (Math.hypot(event.clientX - drag.x, event.clientY - drag.y) > 6) moved = true;
        yaw = drag.yaw + (event.clientX - drag.x) * .55;
        pitch = Math.max(-55, Math.min(55, drag.pitch - (event.clientY - drag.y) * .35));
        draw();
      });
      const release = () => {if (!drag) return; drag = null; viewport.classList.remove('dragging'); returnDisc();};
      viewport.addEventListener('click', event => {
        if (moved) {event.preventDefault(); return;}
        if (event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) return;
      });
      viewport.addEventListener('pointerleave', () => {panX = 0; panY = 0; draw();});
      viewport.addEventListener('pointerup', release); viewport.addEventListener('pointercancel', release); viewport.addEventListener('lostpointercapture', release);
      viewport.addEventListener('keydown', event => {
        if (!['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', 'Home'].includes(event.key)) return;
        event.preventDefault();
        retract();
        if (event.key === 'ArrowLeft') yaw -= 12; if (event.key === 'ArrowRight') yaw += 12;
        if (event.key === 'ArrowUp') pitch = Math.max(-55, pitch - 8); if (event.key === 'ArrowDown') pitch = Math.min(55, pitch + 8);
        if (event.key === 'Home') {yaw = 20; pitch = -7;} draw(); returnDisc();
      });
      this.resizeObserver = new ResizeObserver(() => {
        const {width, height} = viewport.getBoundingClientRect();
        if (width <= 0 || height <= 0) return;
        vw = width;
        scale = Math.max(0.1, Math.min((width - 28) / 630, (height - 34) / 440));
        draw();
      });
      this.resizeObserver.observe(viewport);
      choose(this.getAttribute('design') || 'silicon'); draw();
      this.dataset.disc = 'in';
      Promise.all(Array.from(root.querySelectorAll('img')).map(img => img.decode().catch(() => {}))).then(() => {
        if (this.isConnected && !drag) {if (scrollDriven) reveal(); else returnDisc(350);}
      });
    }
    disconnectedCallback() {this.resizeObserver?.disconnect(); clearTimeout(this.discTimer); clearTimeout(this.turnTimer);}
  }
  customElements.define('sheepstation-cd-case', SheepStationCDCase);
})();
