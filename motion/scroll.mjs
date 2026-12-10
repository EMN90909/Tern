// Tern optional client scroll runtime. MIT OR Apache-2.0.
 // Third-party scripts are pinned, self-hosted application assets.
let loading;
function loadScript(file, available) {
  if (available()) return Promise.resolve();
  return new Promise((resolve,reject)=>{
    const script=document.createElement('script');
    script.src=new URL(file,import.meta.url).href;
    script.async=true;
    script.onload=()=>available()?resolve():reject(new Error('Missing runtime: '+file));
    script.onerror=()=>{script.remove();reject(new Error('Unable to load '+file));};
    document.head.append(script);
  });
}
export function loadScrollLibraries(){
  if (!loading) loading=(async()=>{
    await loadScript('gsap.min.js',()=>!!window.gsap);
    await loadScript('ScrollTrigger.min.js',()=>!!window.ScrollTrigger);
    await loadScript('lenis.min.js',()=>!!window.Lenis);
    return {gsap:window.gsap,ScrollTrigger:window.ScrollTrigger,Lenis:window.Lenis};
  })().catch(error=>{loading=undefined;throw error;});
  return loading;
}
let activeDispose;
let activeLenis;
export function mountScrollScene(root, setup, options={}){
  if(!root?.isConnected) return ()=>{};
  activeDispose?.();
  const media=window.matchMedia('(prefers-reduced-motion: reduce)');
  let disposed=false, generation=0, teardown=()=>{};
  const stop=()=>{generation++;teardown();teardown=()=>{};};
  async function start(){
    stop();
    if(disposed||media.matches||!root.isConnected)return;
    const token=generation;
    try {
      const {gsap,ScrollTrigger,Lenis}=await loadScrollLibraries();
      if(disposed||token!==generation||media.matches||!root.isConnected)return;
      gsap.registerPlugin(ScrollTrigger);
      const lenis=new Lenis({autoRaf:false,smoothWheel:true,syncTouch:false,anchors:false,lerp:.1,
        prevent:node=>!!node.closest?.('pre,textarea,[data-lenis-prevent],.header-nav,.build-noqeri-index'),...options});
      activeLenis=lenis;
      const html=document.documentElement;
      html.classList.add('tern-smooth-scroll');
      const tick=time=>lenis.raf(time*1000);
      const update=()=>ScrollTrigger.update();
      let ctx, sceneCleanup;
      teardown=()=>{
        try {sceneCleanup?.();ctx?.revert();}
        finally {gsap.ticker.remove(tick);lenis.off('scroll',update);lenis.destroy();if(activeLenis===lenis)activeLenis=undefined;html.classList.remove('tern-smooth-scroll');}
      };
      lenis.on('scroll',update);
      gsap.ticker.add(tick);
      ctx=gsap.context(()=>{sceneCleanup=setup({gsap,ScrollTrigger,lenis,root});},root);
      ScrollTrigger.refresh();
      document.fonts?.ready.then(()=>{if(!disposed&&token===generation&&root.isConnected)ScrollTrigger.refresh();});
    } catch(error) {if(token===generation){stop();console.warn('Tern scroll enhancement unavailable; native scrolling remains.',error);}}
  }
  const dispose=()=>{if(disposed)return;disposed=true;stop();media.removeEventListener('change',start);if(activeDispose===dispose)activeDispose=undefined;};
  activeDispose=dispose;
  media.addEventListener('change',start);
  void start();
  return dispose;
}

/** Scroll-distance hold, not a timed lock. Long chapters can be read normally.
 * Pin only after their last content is reachable, and release in both directions. */
export function holdChapter(ScrollTrigger, element, {distance=0.36}={}){
  return ScrollTrigger.create({
    id:'tern-chapter-hold',trigger:element,pin:element,pinSpacing:true,
    start:()=>element.offsetHeight>window.innerHeight?'bottom bottom':'top top',
    end:()=>'+='+Math.max(160,Math.min(420,window.innerHeight*distance)),
    invalidateOnRefresh:true,anticipatePin:1
  });
}

let detailSequence=0;
/** Native modal + reversible shared-image motion. Works without GSAP as well.
 * render({panel,titleId}) returns {image,copy,close}; image is the destination. */
export function createSharedDetail({root,render,threshold=48}){
  let state=null;
  const reduced=()=>window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  const geometry=r=>({left:r.left,top:r.top,width:r.width,height:r.height});
  const capture=el=>geometry(el.getBoundingClientRect());
  const place=(el,r)=>Object.assign(el.style,{
    left:r.left+'px',top:r.top+'px',width:r.width+'px',height:r.height+'px'
  });
  function finish(s,restoreFocus=true){
    if(state!==s)return;
    state=null;
    s.timeline?.kill();
    s.controller.abort();
    s.source.style.visibility=s.sourceVisibility;
    s.trigger.setAttribute('aria-expanded','false');
    s.dialog.close();s.dialog.remove();
    document.documentElement.classList.remove('tern-detail-open');
    if(s.resume){activeLenis?.start();}
    // The modal never consumes document scroll. Restore only if the browser
    // moved the viewport during focus or a mobile layout change.
    if(root.isConnected&&Math.abs(window.scrollY-s.scrollY)>1){
      if(activeLenis)activeLenis.scrollTo(s.scrollY,{immediate:true,force:true});
      else window.scrollTo({top:s.scrollY,behavior:'instant'});
    }
    if(restoreFocus&&s.trigger.isConnected)s.trigger.focus({preventScroll:true});
  }
  function close({immediate=false,restoreFocus=true}={}){
    const s=state;if(!s||s.closing)return;
    s.closing=true;
    const gsap=window.gsap;
    if(immediate||reduced()||!gsap||!s.source.isConnected){finish(s,restoreFocus);return;}
    const from=s.ghost.hidden?capture(s.image):capture(s.ghost);
    s.timeline?.kill();
    s.image.style.visibility='hidden';
    s.ghost.hidden=false;place(s.ghost,from);
    const to=capture(s.source);
    s.timeline=gsap.timeline({onComplete:()=>finish(s,restoreFocus)});
    s.timeline.to(s.copy,{opacity:0,y:10,duration:.22,ease:'power2.out'},0)
      .to(s.panel,{opacity:0,duration:.5,ease:'power2.inOut'},0)
      .to(s.ghost,{...to,duration:.65,ease:'power3.inOut'},0);
  }
  function open(trigger,source,options={}){
    if(state||!root.isConnected||!source?.isConnected)return;
    const from=capture(source);
    const sourceStyle=getComputedStyle(source);
    const dialog=document.createElement('dialog');
    const panel=document.createElement('div');
    dialog.className='tern-shared-detail';
    panel.className='tern-detail-panel';
    const titleId='tern-detail-title-'+(++detailSequence);
    dialog.setAttribute('aria-labelledby',titleId);
    dialog.append(panel);
    const parts=render({panel,titleId,trigger,source,options});
    if(!parts?.image||!parts?.copy||!parts?.close)return;
    const ghost=source.cloneNode(false);
    ghost.removeAttribute('id');ghost.className='tern-detail-ghost';ghost.alt='';
    ghost.setAttribute('aria-hidden','true');
    ghost.style.objectFit=sourceStyle.objectFit;
    ghost.style.objectPosition=sourceStyle.objectPosition;
    parts.image.style.objectFit=sourceStyle.objectFit;
    parts.image.style.objectPosition=sourceStyle.objectPosition;
    dialog.append(ghost);
    const controller=new AbortController();
    const signal=controller.signal;
    const s={dialog,panel,ghost,trigger,source,controller,...parts,
      sourceVisibility:source.style.visibility,scrollY:window.scrollY,
      resume:!!activeLenis&&!activeLenis.isStopped,closing:false,
      readyAt:performance.now()+400,timeline:null};
    state=s;
    trigger.setAttribute('aria-expanded','true');
    document.body.append(dialog);
    if(s.resume)activeLenis.stop();
    document.documentElement.classList.add('tern-detail-open');
    dialog.showModal();
    const to=capture(s.image);
    const gsap=window.gsap;
    if(gsap&&!reduced()&&from.width&&from.height&&to.width&&to.height){
      place(ghost,from);
      source.style.visibility='hidden';
      s.image.style.visibility='hidden';
      s.timeline=gsap.timeline({onComplete:()=>{
        if(state!==s||s.closing)return;
        ghost.hidden=true;s.image.style.visibility='';
        gsap.set(s.copy,{clearProps:'opacity,transform'});
        gsap.set(panel,{clearProps:'opacity'});
      }});
      s.timeline.fromTo(panel,{opacity:0},{opacity:1,duration:.55,ease:'power2.out'},0)
        .fromTo(s.copy,{opacity:0,y:24},{opacity:1,y:0,duration:.48,ease:'power3.out'},.24)
        .to(ghost,{...to,duration:.78,ease:'power3.inOut'},0);
    }else{ghost.hidden=true;}
    let wheel=0,touchY=null,touchTarget=null;
    const canRead=(target,dy)=>{const scroller=target?.closest?.('.tern-detail-copy');
      return !!scroller&&(dy>0?scroller.scrollTop+scroller.clientHeight<scroller.scrollHeight-2:scroller.scrollTop>0);};
    const dismiss=dy=>{
      if(performance.now()<s.readyAt||s.closing)return;
      wheel=dy>0?wheel+dy:0;if(wheel>=threshold)close();
    };
    dialog.addEventListener('wheel',event=>{
      const dy=event.deltaY*(event.deltaMode===1?16:event.deltaMode===2?innerHeight:1);
      if(canRead(event.target,dy))return;
      event.preventDefault();dismiss(dy);
    },{passive:false,signal});
    dialog.addEventListener('touchstart',event=>{touchY=event.touches[0]?.clientY;touchTarget=event.target;},{passive:true,signal});
    dialog.addEventListener('touchend',event=>{
      if(touchY===null||touchY===undefined)return;
      const dy=touchY-(event.changedTouches[0]?.clientY??touchY);
      if(!canRead(touchTarget,dy)&&dy>threshold)dismiss(dy);
      touchY=null;touchTarget=null;
    },{passive:true,signal});
    dialog.addEventListener('cancel',event=>{event.preventDefault();close();},{signal});
    dialog.addEventListener('keydown',event=>{
      if(['PageDown','ArrowDown'].includes(event.key)&&!canRead(event.target,1)){
        event.preventDefault();dismiss(threshold);
      }
    },{signal});
    parts.close.addEventListener('click',()=>close(),{signal});
    parts.close.focus({preventScroll:true});
  }
  return {open,close,isOpen:()=>!!state,dispose:()=>{if(state)finish(state,false);}};
}
