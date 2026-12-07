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
})();
