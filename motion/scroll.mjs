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
      const html=document.documentElement;
      html.classList.add('tern-smooth-scroll');
      const tick=time=>lenis.raf(time*1000);
      const update=()=>ScrollTrigger.update();
      let ctx, sceneCleanup;
      teardown=()=>{
        try {sceneCleanup?.();ctx?.revert();}
        finally {gsap.ticker.remove(tick);lenis.off('scroll',update);lenis.destroy();html.classList.remove('tern-smooth-scroll');}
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
