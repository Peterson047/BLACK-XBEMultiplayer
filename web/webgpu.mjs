import { GuestRenderer } from './gpu-renderer.mjs';
import { createShaderCompiler } from './shader-compiler.mjs';
// Async GPU setup belongs to the browser event loop, before synchronous C++ calls.
export async function createWebGPU(canvas, onLost) {
  const adapter = await navigator.gpu?.requestAdapter();
  if (!adapter) throw new Error('WebGPU sem adaptador disponível neste navegador.');
  const device = await adapter.requestDevice({requiredFeatures:['texture-compression-bc'].filter(f=>adapter.features.has(f))});
  const context = canvas.getContext('webgpu');
  if (!context) { device.destroy(); throw new Error('Canvas WebGPU indisponível.'); }
  const format = navigator.gpu.getPreferredCanvasFormat();
  let encoder = null, alive = true;
  const {default:createSlang}=await import('./slang/slang-wasm.js');
  const compiler=await createShaderCompiler(createSlang);
  const renderer=new GuestRenderer(device,compiler);
  context.configure({ device, format, alphaMode: 'opaque' });
  device.lost.then(info => { alive = false; encoder = null; onLost(info.message || 'Dispositivo WebGPU perdido.'); });
  device.addEventListener('uncapturederror', event => onLost(event.error.message));
  const requireDevice = () => { if (!alive) throw new Error('Dispositivo WebGPU indisponível.'); };
  return {
    resize(width, height) {
      requireDevice();
      if (!width || !height || width > device.limits.maxTextureDimension2D || height > device.limits.maxTextureDimension2D) return 0;
      canvas.width = width; canvas.height = height;
      return 1;
    },
    clear(argb) {
      requireDevice();
      if (encoder) throw new Error('Passe WebGPU anterior ainda não apresentado.');
      device.pushErrorScope('validation');
      encoder = device.createCommandEncoder();
      const pass = encoder.beginRenderPass({ colorAttachments: [{
        view: context.getCurrentTexture().createView(),
        clearValue: { r: ((argb >>> 16) & 255) / 255, g: ((argb >>> 8) & 255) / 255, b: (argb & 255) / 255, a: (argb >>> 24) / 255 },
        loadOp: 'clear', storeOp: 'store',
      }] });
      pass.end();
    },
    clearGuest(...args) { requireDevice();renderer.clearGuest(...args); },
    readbackBytes(...args) { return renderer.readbackBytes(...args); },
    readback(...args) { return renderer.readback(...args); },
    hasTarget(...args) { return renderer.hasTarget(...args); },
    setGamma(ramp) { requireDevice();renderer.setGamma(ramp); },
    presentGuest(front) { requireDevice();void renderer.presentGuest(front,context.getCurrentTexture().createView(),format); },
    drawGuest(command) { requireDevice();renderer.drawGuest(command); },
    flush() { requireDevice(); if (encoder) { device.queue.submit([encoder.finish()]); encoder = null; } void renderer.flush(); },
    present() { this.flush(); },
    async validate() {
      await device.queue.onSubmittedWorkDone();
      const error = await device.popErrorScope();
      if (error) throw new Error(error.message);
    },
  };
}
