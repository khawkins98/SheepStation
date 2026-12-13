(() => {
const page=document.body.dataset.page;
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

/* Art-first screenshot slideshows ([data-deck]) + native <dialog> lightbox.
   Slide metadata stays declarative in inline JSON so pages work cleanly
   without JavaScript and check_site.py validates all local refs. */
const decks=[...document.querySelectorAll('[data-deck]')];
if(decks.length){
 let lbDialog=null;
 let lbSlides=[];
 let lbIndex=0;
 let lbTitle='';
 let lbTrigger=null;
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
  lbDialog.addEventListener('close',()=>{if(lbTrigger)lbTrigger.focus();});
  lbDialog._render=renderLb;
  return lbDialog;
 }

 function openLightbox(slides,index,title,trigger){
  const dlg=ensureLightbox();
  lbSlides=slides;
  lbIndex=index;
  lbTitle=title;
  lbTrigger=trigger||null;
  dlg._render();
  if(typeof dlg.showModal==='function'){dlg.showModal();}
  else{window.open(slides[index].url,'_blank','noopener');}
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

  deck._select=update;
  prevBtn?.addEventListener('click',()=>update(idx-1));
  nextBtn?.addEventListener('click',()=>update(idx+1));
  tabBtns.forEach((b,k)=>{
   const target=b.dataset.deckIndex!==undefined?Number(b.dataset.deckIndex):k;
   b.addEventListener('click',()=>update(target));
  });
  zoomBtn?.addEventListener('click',()=>openLightbox(slides,idx,title,zoomBtn));
  if(stageEl){
   stageEl.addEventListener('click',()=>openLightbox(slides,idx,title,stageEl));
   stageEl.addEventListener('keydown',event=>{
    if(event.key==='Enter'||event.key===' '){event.preventDefault();openLightbox(slides,idx,title,stageEl);}
    else if(event.key==='ArrowLeft'&&slides.length>1){event.preventDefault();update(idx-1);}
    else if(event.key==='ArrowRight'&&slides.length>1){event.preventDefault();update(idx+1);}
   });
  }
  update(0);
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

/* Homepage old-school release announcement modal: opens once per session
   (or anytime via ?promo=1 or the Announcement link in the news bar). */
const promoModal=document.getElementById('rc2-promo-modal');
if(promoModal && typeof promoModal.showModal==='function'){
 const promoKey='ss-rc2-unclassic-promo-v1';
 const forcePromo=new URLSearchParams(location.search).get('promo')==='1';
 const markSeen=()=>{try{sessionStorage.setItem(promoKey,'1');}catch{}};
 const hasSeen=()=>{try{return sessionStorage.getItem(promoKey)==='1';}catch{return false;}};

 if(!('closedBy' in HTMLDialogElement.prototype)){
  const outside=(e)=>{
   const r=promoModal.getBoundingClientRect();
   return e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom;
  };
  let pressedOutside=false;
  promoModal.addEventListener('pointerdown',e=>{pressedOutside=outside(e);});
  promoModal.addEventListener('pointerup',e=>{if(pressedOutside&&outside(e))promoModal.close();});
 }

 promoModal.addEventListener('close',()=>{
  markSeen();
  promoModal.returnValue='';
 });

 document.querySelectorAll('[data-open-promo]').forEach(btn=>{
  btn.addEventListener('click',()=>{if(!promoModal.open)promoModal.showModal();});
 });

 if(forcePromo||!hasSeen()){
  promoModal.showModal();
 }
}
})();
