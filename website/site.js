(() => {
const page=document.body.dataset.page;

/* Responsive grouped site navigation: collapses into a native popover Menu
   whenever the inline header row does not fit, and switches nested submenus
   between floating popovers (wide) and inline disclosures (narrow). */
const mast=document.querySelector('header.mast');
const siteMenu=mast?.querySelector('#site-menu');
if(mast && siteMenu){
 const supportsPopover=Object.hasOwn(HTMLElement.prototype,'popover');
 const supportsPositionArea=typeof CSS!=='undefined'&&CSS.supports('position-area','block-end');
 const hoverQuery=matchMedia('(hover: hover)');
 const dropdowns=[...siteMenu.querySelectorAll('.nav-dropdown')].map(item=>{
  const trigger=item.querySelector('.dropdown-trigger');
  const submenu=item.querySelector('.dropdown-list');
  return {item,trigger,submenu,preview:false};
 }).filter(d=>d.trigger&&d.submenu);
 const menuBtn=mast.querySelector('.menu-button');

 let isWide=false;
 let lastCollapsedWidth=0;

 const positionFallback=(trigger,submenu)=>{
  if(supportsPositionArea)return;
  const tr=trigger.getBoundingClientRect();
  const sr=submenu.getBoundingClientRect();
  let top=tr.bottom+7;
  if(top+sr.height>innerHeight-8&&tr.top-sr.height-7>=8){
   top=tr.top-sr.height-7;
  }
  const left=Math.max(8,Math.min(tr.left,innerWidth-sr.width-8));
  submenu.style.top=`${Math.round(top)}px`;
  submenu.style.left=`${Math.round(left)}px`;
 };

 const closeAllSubmenus=(except=null)=>{
  dropdowns.forEach(d=>{
   if(d===except)return;
   d.preview=false;
   if(isWide&&supportsPopover&&d.submenu.matches(':popover-open')){
    d.submenu.hidePopover();
   }else if(!isWide){
    d.submenu.hidden=true;
    d.trigger.setAttribute('aria-expanded','false');
   }
  });
 };

 const syncLayout=(forceMeasure=false)=>{
  const currentWidth=mast.clientWidth;
  if(!isWide&&!forceMeasure&&currentWidth<=lastCollapsedWidth)return;
  const wasMenuOpen=!isWide&&supportsPopover&&siteMenu.matches(':popover-open');

  mast.classList.add('is-measuring');
  if(supportsPopover)siteMenu.removeAttribute('popover');
  dropdowns.forEach(d=>{
   d.preview=false;
   if(supportsPopover)d.submenu.removeAttribute('popover');
   d.submenu.hidden=true;
   d.trigger.setAttribute('aria-expanded','false');
  });
  mast.classList.add('is-wide');
  const wide=mast.scrollWidth<=mast.clientWidth+1;

  isWide=wide;
  if(wide){
   siteMenu.hidden=false;
   dropdowns.forEach(d=>{
    if(supportsPopover){
     d.submenu.setAttribute('popover','auto');
     d.submenu.hidden=false;
    }else{
     d.submenu.hidden=true;
    }
    d.trigger.setAttribute('aria-expanded','false');
   });
  }else{
   lastCollapsedWidth=currentWidth;
   mast.classList.remove('is-wide');
   if(supportsPopover){
    siteMenu.setAttribute('popover','auto');
    siteMenu.hidden=false;
    if(wasMenuOpen)siteMenu.showPopover();
   }else{
    siteMenu.hidden=!wasMenuOpen;
   }
   dropdowns.forEach(d=>{
    if(supportsPopover)d.submenu.removeAttribute('popover');
    d.submenu.hidden=true;
    d.trigger.setAttribute('aria-expanded','false');
   });
  }
  requestAnimationFrame(()=>mast.classList.remove('is-measuring'));
 };

 if(!supportsPopover&&menuBtn){
  menuBtn.addEventListener('click',()=>{
   siteMenu.hidden=!siteMenu.hidden;
   menuBtn.setAttribute('aria-expanded',String(!siteMenu.hidden));
  });
 }

 dropdowns.forEach(d=>{
  const {item,trigger,submenu}=d;
  if(supportsPopover){
   submenu.addEventListener('toggle',event=>{
    if(!isWide)return;
    const open=event.newState==='open';
    trigger.setAttribute('aria-expanded',String(open));
    if(open){
     positionFallback(trigger,submenu);
    }else{
     d.preview=false;
    }
   });
  }

  trigger.addEventListener('click',event=>{
   if(isWide&&supportsPopover){
    if(d.preview&&submenu.matches(':popover-open')){
     d.preview=false;
     event.preventDefault();
    }
    return;
   }
   event.preventDefault();
   const nextHidden=!submenu.hidden;
   if(!nextHidden)closeAllSubmenus(d);
   submenu.hidden=nextHidden;
   trigger.setAttribute('aria-expanded',String(!nextHidden));
  });

  item.addEventListener('pointerenter',event=>{
   if(!isWide||!supportsPopover||!hoverQuery.matches||event.pointerType==='touch')return;
   if(!submenu.matches(':popover-open')){
    d.preview=true;
    try{submenu.showPopover({source:trigger});}catch{submenu.showPopover();}
   }
  });

  item.addEventListener('pointerleave',()=>{
   if(!isWide||!supportsPopover||!d.preview)return;
   d.preview=false;
   if(submenu.matches(':popover-open'))submenu.hidePopover();
  });

  item.addEventListener('focusout',event=>{
   if(!isWide)return;
   if(event.relatedTarget&&!item.contains(event.relatedTarget)){
    d.preview=false;
    if(supportsPopover&&submenu.matches(':popover-open'))submenu.hidePopover();
    else if(!supportsPopover){submenu.hidden=true;trigger.setAttribute('aria-expanded','false');}
   }
  });
 });

 syncLayout(true);
 if(typeof ResizeObserver==='function'){
  const ro=new ResizeObserver(()=>syncLayout(false));
  ro.observe(mast);
  ro.observe(siteMenu);
 }else{
  addEventListener('resize',()=>syncLayout(true));
 }
}

const galleryImages=[
 {src:'setup-live-20261203/setup-disk-choices.webp',width:600,height:660,alt:'SheepStation Choose Your Mac OS Installer assistant',caption:'01 / Choose your installer and disk · interface capture.'},
 {src:'library-current.webp',width:560,height:440,alt:'SheepStation Library showing a Mac OS 9.2.2 Mac',caption:'02 / Your Mac in the Library · interface capture.'},
 {src:'console-native-finder.webp',width:640,height:520,alt:'Mac OS 9.2.2 Finder desktop in a native SheepStation macOS window',caption:'03 / Your Mac reaches the Finder in its own macOS window.'}
];
const tabs=[...document.querySelectorAll('[data-slide]')];
if(tabs.length){
 const slideEl=document.getElementById('setup-slide');
 const captionEl=document.getElementById('setup-caption');
 const positionEl=document.getElementById('setup-position');
 const panelEl=document.getElementById('setup-panel');
 const fullEl=document.getElementById('setup-full');
 const totalLabel=String(tabs.length).padStart(2,'0');
 let active=0;
 function select(i,focus=false){
  active=(i+tabs.length)%tabs.length;
  tabs.forEach((t,k)=>{t.setAttribute('aria-selected',String(k===active));t.tabIndex=k===active?0:-1;});
  const data=galleryImages[active];
  if(!data)return;
  if(slideEl){slideEl.src='assets/'+data.src;slideEl.alt=data.alt;slideEl.width=data.width;slideEl.height=data.height;}
  if(captionEl)captionEl.textContent=data.caption;
  if(positionEl)positionEl.textContent=String(active+1).padStart(2,'0')+' / '+totalLabel;
  if(panelEl)panelEl.setAttribute('aria-labelledby',tabs[active].id);
  if(fullEl)fullEl.href='assets/'+data.src;
  if(focus)tabs[active].focus();
 }
 tabs.forEach((tab,i)=>{
  tab.addEventListener('click',()=>select(i));
  tab.addEventListener('keydown',event=>{
   const moves={ArrowDown:i+1,ArrowRight:i+1,ArrowUp:i-1,ArrowLeft:i-1,Home:0,End:tabs.length-1};
   if(event.key in moves){event.preventDefault();select(moves[event.key],true);}
  });
 });
 document.querySelector('[data-gallery-prev]')?.addEventListener('click',()=>select(active-1));
 document.querySelector('[data-gallery-next]')?.addEventListener('click',()=>select(active+1));
}

/* Art-first screenshot slideshows ([data-deck]), 3D Cover Flow ([data-coverflow]),
   and shared native <dialog> lightbox. Slide metadata stays declarative in HTML so
   pages work cleanly without JavaScript and check_site.py validates all local refs. */
const decks=[...document.querySelectorAll('[data-deck]')];
const coverflows=[...document.querySelectorAll('[data-coverflow]')];
if(decks.length||coverflows.length){
 let lbDialog=null;
 let lbSlides=[];
 let lbIndex=0;
 let lbTitle='';
 let lbTrigger=null;
 let lbOnStep=null;
 let lbOnClose=null;
 let touchStartX=null;
 let touchStartY=null;

 function ensureLightbox(){
  if(lbDialog)return lbDialog;
  lbDialog=document.createElement('dialog');
  lbDialog.className='ss-lightbox';
  lbDialog.setAttribute('aria-label','Screenshot viewer');
  lbDialog.innerHTML=`
   <div class="ss-lb-shell">
    <div class="ss-lb-bar">
     <strong class="ss-lb-title"></strong>
     <span class="ss-lb-count" aria-live="polite"></span>
     <button type="button" class="ss-lb-close" aria-label="Close viewer">Close</button>
    </div>
    <figure class="ss-lb-figure">
     <div class="ss-lb-stage">
      <img class="ss-lb-img" alt="">
     </div>
     <figcaption class="ss-lb-caption"></figcaption>
    </figure>
    <div class="ss-lb-nav">
     <button type="button" class="ss-lb-prev" aria-label="Previous image">← Previous</button>
     <a class="ss-lb-open" target="_blank" rel="noopener">Open full image ↗</a>
     <button type="button" class="ss-lb-next" aria-label="Next image">Next →</button>
    </div>
   </div>`;
  document.body.appendChild(lbDialog);
  const renderLb=()=>{
   const item=lbSlides[lbIndex];
   if(!item)return;
   const img=lbDialog.querySelector('.ss-lb-img');
   img.src=item.url;
   img.alt=item.alt||'';
   img.classList.toggle('is-capture',item.kind==='capture');
   lbDialog.querySelector('.ss-lb-title').textContent=item.feature||lbTitle;
   lbDialog.querySelector('.ss-lb-count').textContent=lbSlides.length>1?`${lbIndex+1} / ${lbSlides.length}`:'';
   lbDialog.querySelector('.ss-lb-caption').textContent=item.caption||item.alt||'';
   lbDialog.querySelector('.ss-lb-open').href=item.url;
   const multi=lbSlides.length>1;
   lbDialog.querySelector('.ss-lb-prev').hidden=!multi;
   lbDialog.querySelector('.ss-lb-next').hidden=!multi;
  };
  const stepLb=(delta)=>{
   if(lbSlides.length<2)return;
   lbIndex=(lbIndex+delta+lbSlides.length)%lbSlides.length;
   renderLb();
   lbOnStep?.(lbIndex);
  };
  lbDialog.querySelector('.ss-lb-close').addEventListener('click',()=>lbDialog.close());
  lbDialog.querySelector('.ss-lb-prev').addEventListener('click',()=>stepLb(-1));
  lbDialog.querySelector('.ss-lb-next').addEventListener('click',()=>stepLb(1));
  lbDialog.addEventListener('click',event=>{if(event.target===lbDialog)lbDialog.close();});
  lbDialog.addEventListener('keydown',event=>{
   if(event.key==='ArrowLeft'){event.preventDefault();stepLb(-1);}
   else if(event.key==='ArrowRight'){event.preventDefault();stepLb(1);}
  });
  lbDialog.addEventListener('touchstart',event=>{
   if(event.touches.length===1){
    touchStartX=event.touches[0].clientX;
    touchStartY=event.touches[0].clientY;
   }else{
    touchStartX=null;
    touchStartY=null;
   }
  },{passive:true});
  lbDialog.addEventListener('touchcancel',()=>{touchStartX=null;touchStartY=null;},{passive:true});
  lbDialog.addEventListener('touchend',event=>{
   if(touchStartX===null||touchStartY===null||!event.changedTouches.length)return;
   const dx=event.changedTouches[0].clientX-touchStartX;
   const dy=event.changedTouches[0].clientY-touchStartY;
   touchStartX=null;
   touchStartY=null;
   if(Math.abs(dx)>44&&Math.abs(dx)>Math.abs(dy)*1.2)stepLb(dx<0?1:-1);
  },{passive:true});
  lbDialog.addEventListener('close',()=>{
   const onClose=lbOnClose;
   lbOnStep=null;
   lbOnClose=null;
   if(lbTrigger)lbTrigger.focus();
   onClose?.();
  });
  lbDialog._render=renderLb;
  return lbDialog;
 }

 function openLightbox(slides,index,title,trigger,hooks={}){
  const dlg=ensureLightbox();
  lbSlides=slides;
  lbIndex=index;
  lbTitle=title;
  lbTrigger=trigger||null;
  lbOnStep=hooks.onStep||null;
  lbOnClose=hooks.onClose||null;
  dlg._render();
  if(typeof dlg.showModal==='function'){dlg.showModal();}
  else{
   lbOnStep=null;
   lbOnClose=null;
   hooks.onClose?.();
   window.open(slides[index].url,'_blank','noopener');
  }
 }

 decks.forEach(deck=>{
  const img=deck.querySelector('[data-deck-img]');
  const dataEl=deck.querySelector('script[type="application/json"]');
  if(!img||!dataEl)return;
  let slides;
  try{slides=JSON.parse(dataEl.textContent);}catch{return;}
  if(!Array.isArray(slides)||!slides.length)return;
  let idx=0;
  const title=deck.dataset.deckTitle||'SheepStation';
  const captionEl=deck.querySelector('[data-deck-caption]');
  const statusEl=deck.querySelector('[data-deck-status]');
  const featureEl=deck.querySelector('[data-deck-feature]');
  const tabBtns=[...deck.querySelectorAll('[data-deck-tab]')];
  const prevBtn=deck.querySelector('[data-deck-prev]');
  const nextBtn=deck.querySelector('[data-deck-next]');
  const zoomBtn=deck.querySelector('[data-deck-zoom]');
  const stageEl=deck.querySelector('[data-deck-stage]');

  const update=(nextIdx)=>{
   idx=(nextIdx+slides.length)%slides.length;
   const s=slides[idx];
   img.src=s.url;
   img.alt=s.alt||'';
   if(s.w)img.width=s.w;
   if(s.h)img.height=s.h;
   deck.dataset.frameKind=s.kind||'art';
   if(captionEl&&s.caption)captionEl.textContent=s.caption;
   if(featureEl&&s.feature)featureEl.textContent=s.feature;
   if(statusEl){
    const label=s.label||(s.kind==='capture'?'Real screenshot':'Artwork');
    statusEl.textContent=`${idx+1} / ${slides.length} · ${label}`;
   }
   tabBtns.forEach((b,k)=>{
    const target=b.dataset.deckIndex!==undefined?Number(b.dataset.deckIndex):k;
    const on=b.dataset.deckChapter!==undefined&&s.chapter!==undefined
     ?b.dataset.deckChapter===String(s.chapter)
     :target===idx;
    b.setAttribute('aria-pressed',String(on));
    b.classList.toggle('is-active',on);
   });
  };

  const autoplayMs=Number(deck.dataset.deckAutoplay||0);
  const toggleBtn=deck.querySelector('[data-deck-toggle]');
  const reducedMotion=matchMedia('(prefers-reduced-motion: reduce)');
  let manual=false;
  let hoverPaused=false;
  let focusPaused=false;
  let timer=null;

  const anyDialogOpen=()=>Boolean(document.querySelector('dialog[open]'));
  const syncToggle=()=>{
   if(!toggleBtn)return;
   if(!(autoplayMs>0)||slides.length<2||reducedMotion.matches){
    toggleBtn.hidden=true;
    return;
   }
   toggleBtn.hidden=false;
   toggleBtn.setAttribute('aria-pressed',String(manual));
   toggleBtn.textContent=manual?'Resume slideshow':'Pause slideshow';
  };
  const clearTimer=()=>{
   if(timer!==null){clearInterval(timer);timer=null;}
  };
  const startTimer=()=>{
   if(!(autoplayMs>0)||slides.length<2||manual||hoverPaused||focusPaused||reducedMotion.matches||document.hidden||anyDialogOpen())return;
   clearTimer();
   timer=setInterval(()=>{
    if(manual||hoverPaused||focusPaused||reducedMotion.matches||document.hidden||anyDialogOpen()){clearTimer();return;}
    update(idx+1);
   },autoplayMs);
  };
  const selectManual=(nextIdx)=>{
   manual=true;
   clearTimer();
   syncToggle();
   update(nextIdx);
  };
  const syncModalState=()=>{
   if(anyDialogOpen()){clearTimer();}
   else{
    hoverPaused=deck.matches(':hover');
    focusPaused=deck.contains(document.activeElement);
    startTimer();
   }
  };
  const openDeckLightbox=(trigger)=>{
   clearTimer();
   openLightbox(slides,idx,title,trigger,{
    onStep:(nextIdx)=>{selectManual(nextIdx);},
    onClose:()=>{syncModalState();}
   });
  };

  deck._select=selectManual;
  deck._syncAutoplay=syncModalState;
  prevBtn?.addEventListener('click',()=>selectManual(idx-1));
  nextBtn?.addEventListener('click',()=>selectManual(idx+1));
  tabBtns.forEach((b,k)=>{
   const target=b.dataset.deckIndex!==undefined?Number(b.dataset.deckIndex):k;
   b.addEventListener('click',()=>selectManual(target));
  });
  toggleBtn?.addEventListener('click',()=>{
   manual=!manual;
   syncToggle();
   if(manual){clearTimer();}
   else{
    hoverPaused=false;
    focusPaused=false;
    startTimer();
   }
  });
  zoomBtn?.addEventListener('click',()=>openDeckLightbox(zoomBtn));
  if(stageEl){
   stageEl.addEventListener('click',()=>openDeckLightbox(stageEl));
   stageEl.addEventListener('keydown',event=>{
    if(event.key==='Enter'||event.key===' '){event.preventDefault();openDeckLightbox(stageEl);}
    else if(event.key==='ArrowLeft'&&slides.length>1){event.preventDefault();selectManual(idx-1);}
    else if(event.key==='ArrowRight'&&slides.length>1){event.preventDefault();selectManual(idx+1);}
   });
  }
  if(autoplayMs>0&&slides.length>1){
   deck.addEventListener('pointerenter',event=>{
    if(event.pointerType==='touch')return;
    hoverPaused=true;
    clearTimer();
   });
   deck.addEventListener('pointerleave',event=>{
    if(event.pointerType==='touch')return;
    hoverPaused=false;
    startTimer();
   });
   deck.addEventListener('focusin',()=>{
    focusPaused=true;
    clearTimer();
   });
   deck.addEventListener('focusout',event=>{
    if(event.relatedTarget&&deck.contains(event.relatedTarget))return;
    focusPaused=false;
    startTimer();
   });
   document.addEventListener('visibilitychange',()=>{if(document.hidden)clearTimer();else startTimer();});
   reducedMotion.addEventListener?.('change',()=>{syncToggle();if(reducedMotion.matches)clearTimer();else startTimer();});
  }
  update(0);
  syncToggle();
  startTimer();
 });

 document.querySelectorAll('[data-deck-jump]').forEach(link=>{
  link.addEventListener('click',()=>{
   const targetDeck=document.getElementById(link.dataset.deckJump);
   const targetIdx=Number(link.dataset.deckIndex||0);
   if(targetDeck&&typeof targetDeck._select==='function'){
    targetDeck._select(targetIdx);
   }
  });
 });

 coverflows.forEach(cf=>{
  const items=[...cf.querySelectorAll('[data-cf-item]')];
  if(!items.length)return;
  const stage=cf.querySelector('[data-cf-stage]');
  const pillsWrap=cf.querySelector('[data-cf-pills]');
  const titleEl=cf.querySelector('[data-cf-title]');
  const captionEl=cf.querySelector('[data-cf-caption]');
  const readout=cf.querySelector('.cf-readout');
  const controls=cf.querySelector('.cf-controls');
  const prevBtn=cf.querySelector('[data-cf-prev]');
  const nextBtn=cf.querySelector('[data-cf-next]');
  const zoomBtn=cf.querySelector('[data-cf-zoom]');
  const lbGroupTitle=cf.dataset.coverflowTitle||'UnClassic live captures';
  const slides=items.map((fig,i)=>{
   const img=fig.querySelector('img');
   const cap=fig.querySelector('figcaption')?.textContent?.trim()||'';
   const title=fig.dataset.title||`Screen ${i+1}`;
   return {
    pill:fig.dataset.pill||title,
    feature:title,
    url:img?.getAttribute('src')||'',
    alt:img?.getAttribute('alt')||title,
    caption:cap,
    kind:'capture'
   };
  });

  let active=Math.max(0,Math.min(items.length-1,Number(cf.dataset.coverflowStart||0)));
  const pillBtns=slides.map((s,i)=>{
   const b=document.createElement('button');
   b.type='button';
   b.className='cf-pill';
   b.textContent=s.pill;
   b.addEventListener('click',()=>go(i));
   pillsWrap?.appendChild(b);
   return b;
  });

  const relOffset=(i,cur,n)=>{
   let d=i-cur;
   if(d>n/2)d-=n;
   if(d<-n/2)d+=n;
   return d;
  };

  const go=(next)=>{
   const n=items.length;
   active=((next%n)+n)%n;
   items.forEach((fig,i)=>{
    const d=relOffset(i,active,n);
    fig.dataset.pos=Math.abs(d)<=2?String(d):'far';
    fig.setAttribute('aria-current',i===active?'true':'false');
   });
   pillBtns.forEach((b,i)=>b.setAttribute('aria-pressed',String(i===active)));
   if(titleEl)titleEl.textContent=`${active+1} / ${n} · ${slides[active].feature}`;
   if(captionEl)captionEl.textContent=slides[active].caption;
  };

  const allowZoom=Boolean(zoomBtn);
  let suppressClickUntil=0;

  items.forEach((fig,i)=>{
   fig.addEventListener('click',event=>{
    if(Date.now()<suppressClickUntil)return;
    event.stopPropagation();
    if(i!==active){
     go(i);
    }else if(allowZoom){
     openLightbox(slides,active,lbGroupTitle,stage||zoomBtn);
    }else{
     const r=fig.getBoundingClientRect();
     const x=event.clientX-r.left;
     if(x<r.width*0.35)go(active-1);
     else if(x>r.width*0.65)go(active+1);
    }
   });
  });

  prevBtn?.addEventListener('click',()=>go(active-1));
  nextBtn?.addEventListener('click',()=>go(active+1));
  zoomBtn?.addEventListener('click',()=>openLightbox(slides,active,lbGroupTitle,zoomBtn));

  if(stage){
   stage.addEventListener('click',event=>{
    if(Date.now()<suppressClickUntil)return;
    if(event.target.closest('[data-cf-item]'))return;
    const r=stage.getBoundingClientRect();
    go(active+(event.clientX-r.left<r.width/2?-1:1));
   });
   stage.addEventListener('keydown',event=>{
    if(event.key==='ArrowLeft'){event.preventDefault();go(active-1);}
    else if(event.key==='ArrowRight'){event.preventDefault();go(active+1);}
    else if(allowZoom&&(event.key==='Enter'||event.key===' ')){event.preventDefault();openLightbox(slides,active,lbGroupTitle,stage);}
   });
   let startX=null;
   let startY=null;
   let activePointerId=null;
   const clearDrag=()=>{
    startX=null;
    startY=null;
    activePointerId=null;
    stage.classList.remove('is-dragging');
   };
   stage.addEventListener('pointerdown',event=>{
    if(event.pointerType==='mouse'&&event.button!==0)return;
    startX=event.clientX;
    startY=event.clientY;
    activePointerId=event.pointerId;
    stage.classList.add('is-dragging');
   });
   stage.addEventListener('pointercancel',clearDrag);
   stage.addEventListener('pointerup',event=>{
    if(startX===null||startY===null)return;
    if(activePointerId!==null&&event.pointerId!==activePointerId)return;
    const dx=event.clientX-startX;
    const dy=event.clientY-startY;
    clearDrag();
    if(Math.abs(dx)>30&&Math.abs(dx)>Math.abs(dy)*1.1){
     suppressClickUntil=Date.now()+250;
     go(active+(dx<0?1:-1));
    }
   });
   let wheelAccum=0;
   let wheelLockUntil=0;
   let wheelResetTimer=0;
   stage.addEventListener('wheel',event=>{
    if(Math.abs(event.deltaX)<=Math.abs(event.deltaY)||Math.abs(event.deltaX)<4)return;
    event.preventDefault();
    const now=Date.now();
    if(now<wheelLockUntil)return;
    wheelAccum+=event.deltaX;
    clearTimeout(wheelResetTimer);
    wheelResetTimer=setTimeout(()=>{wheelAccum=0;},180);
    if(Math.abs(wheelAccum)>=32){
     go(active+(wheelAccum>0?1:-1));
     wheelAccum=0;
     wheelLockUntil=now+360;
    }
   },{passive:false});
  }

  go(active);
  cf.classList.add('is-enhanced');
  if(readout)readout.hidden=false;
  if(controls)controls.hidden=false;
  requestAnimationFrame(()=>requestAnimationFrame(()=>cf.classList.add('is-animated')));
 });
}

if(page==='download'){
 const story=document.querySelector('.alpha-story');
 const cd=story?.querySelector('sheepstation-cd-case');
 if(story && cd){
  let frame;
  const update=()=>{
   frame=null;
   const rect=story.getBoundingClientRect();
   const progress=Math.max(0,Math.min(1,-rect.top/Math.max(1,rect.height-innerHeight)));
   cd.setScrollProgress?.(progress);
  };
  const schedule=()=>{if(!frame)frame=requestAnimationFrame(update);};
  addEventListener('scroll',schedule,{passive:true});
  addEventListener('resize',schedule);
  customElements.whenDefined('sheepstation-cd-case').then(schedule);
 }
}

/* Homepage old-school release announcement modal: opens on demand from the
   news bar Announcement button or ?promo=1 so first-time visitors see the
   product hero cleanly before any dialog appears. */
const promoModal=document.getElementById('release-promo-modal');
if(promoModal && typeof promoModal.showModal==='function'){
 const forcePromo=new URLSearchParams(location.search).get('promo')==='1';

 if(!('closedBy' in HTMLDialogElement.prototype)){
  const outside=(e)=>{
   const r=promoModal.getBoundingClientRect();
   return e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom;
  };
  let pressedOutside=false;
  promoModal.addEventListener('pointerdown',e=>{pressedOutside=outside(e);});
  promoModal.addEventListener('pointerup',e=>{if(pressedOutside&&outside(e))promoModal.close();});
 }

 const syncDecks=()=>decks.forEach(d=>d._syncAutoplay?.());

 promoModal.addEventListener('close',()=>{
  promoModal.returnValue='';
  syncDecks();
 });

 document.querySelectorAll('[data-open-promo]').forEach(btn=>{
  btn.addEventListener('click',()=>{if(!promoModal.open){promoModal.showModal();syncDecks();}});
 });

 if(forcePromo){
  promoModal.showModal();
  syncDecks();
 }
}
})();
