// The DOM owns CSS layout; only the renderer worker owns canvas backing pixels.
export function displaySize(width,height,dpr=1) {
  if(!Number.isFinite(width)||!Number.isFinite(height)||width<=0||height<=0)return null;
  const density=Number.isFinite(dpr)&&dpr>0?dpr:1;
  return {width:Math.max(1,Math.round(width*density)),height:Math.max(1,Math.round(height*density))};
}
export function attachDisplay(container,send,{onError=console.error}={}) {
  let frame=0,timer=0,last='',disposed=false;
  const update=()=>{
    frame=0;if(disposed)return;
    const rect=container.getBoundingClientRect(),size=displaySize(rect.width,rect.height,devicePixelRatio);
    if(!size)return;
    const key=`${size.width}x${size.height}`;
    if(key!==last){last=key;send(size);}
  };
  // The canvas is CSS-stretched while the window is being dragged; the backing
  // store (and every scaled render target) follows once the size settles.
  const schedule=()=>{clearTimeout(timer);timer=setTimeout(()=>{if(!frame)frame=requestAnimationFrame(update);},last?150:0);};
  const observer=new ResizeObserver(schedule);observer.observe(container);
  let density;
  const watchDensity=()=>{
    density?.removeEventListener('change',densityChanged);
    density=matchMedia(`(resolution: ${devicePixelRatio}dppx)`);density.addEventListener('change',densityChanged);
  };
  const densityChanged=()=>{watchDensity();schedule();};watchDensity();
  addEventListener('resize',schedule);document.addEventListener('fullscreenchange',schedule);
  schedule();
  return {
    refresh(){last='';schedule();},
    async fullscreen(){try{if(document.fullscreenElement===container)await document.exitFullscreen();else await container.requestFullscreen();}catch(error){onError(error);}},
    dispose(){disposed=true;clearTimeout(timer);observer.disconnect();cancelAnimationFrame(frame);density?.removeEventListener('change',densityChanged);removeEventListener('resize',schedule);document.removeEventListener('fullscreenchange',schedule);}
  };
}
