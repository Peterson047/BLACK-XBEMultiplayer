// Lower the shared generator's numbered texture samples, preserving nested UV
// expressions. Bias is a per-draw uniform, so changing it never recompiles shaders.
function samplerBiasSource(source) {
  const pattern = /tex([0-3])\.Sample\(smp\1\s*,/g;
  let result = '', from = 0, match;
  while ((match = pattern.exec(source))) {
    const opening = source.indexOf('(', match.index);
    let depth = 1, end = opening + 1;
    for (; end < source.length && depth; end++) {
      if (source[end] === '(') depth++;
      else if (source[end] === ')') depth--;
    }
    if (depth) throw new Error('Unbalanced shared texture sample');
    result += source.slice(from, match.index) + `tex${match[1]}.SampleBias(`
      + source.slice(opening + 1, end - 1) + `, webLodBias[${match[1]}])`;
    from = end; pattern.lastIndex = end;
  }
  return 'cbuffer WebSampler : register(b2) { float4 webLodBias; };\n' + result + source.slice(from);
}

// Slang is a separate compiler module; the game/runtime keeps its Memory64 ABI.
// Initialize asynchronously before entering guest execution. Compilation itself
// is synchronous, so a guest draw never disappears while a shader is pending.
export async function createShaderCompiler(createSlang, options = {}) {
  const slang = await createSlang(options);
  if (slang.getVersionString() !== '2026.21') throw new Error(`Unsupported Slang version: ${slang.getVersionString()}`);
  let global = slang.createGlobalSession();
  if (!global) throw new Error('Slang global session initialization failed');
  const cache = new Map();
  let nextShaderId = 1;
  const checked = (result, step) => {
    if (!result) throw new Error(`Slang ${step}: ${slang.getLastError()?.message || 'compilation failed'}`);
    return result;
  };
  return {
    compile(source, stage, {samplerBias = false} = {}) {
      if (!global) throw new Error('Shader compiler unavailable');
      if (stage !== 'vertex' && stage !== 'fragment') throw new Error(`Unsupported shader stage: ${stage}`);
      const key = `${stage}\0${samplerBias}\0${source}`;
      if (cache.has(key)) return cache.get(key);
      // Match Vulkan's explicit binding map: VC=0, DC=1, textures=2..5,
      // samplers=6..9. HLSL register classes otherwise overlap in WebGPU.
      if (samplerBias) {
        if (stage !== 'fragment') throw new Error('Sampler bias requires fragment stage');
        source = samplerBiasSource(source);
      }
      const mapped = source.replaceAll('Texture2D<float>', 'DepthTexture2D').replace(/^([^\n]*): register\(([bst])(\d+)\)/gm, (match, declaration, kind, index) => {
        index = Number(index);
        if (index > (kind === 'b' ? (samplerBias ? 2 : 1) : 3)) throw new Error(`Unsupported shader register ${kind}${index}`);
        const binding = kind === 'b' ? (index === 2 ? 10 : index) : index + (kind === 't' ? 2 : 6);
        return `[[vk::binding(${binding}, 0)]] ${declaration}: register(${kind}${index})`;
      });
      // The native shaderc HLSL path uses column-major matrices. Preserve its
      // memory layout, and ask the compiler to preserve precise FP expressions.
      const session = checked(global.createSession({targets:[{format:28,floatingPointMode:2}],defaultMatrixLayoutMode:2}), 'session');
      let module, entry, composite, linked;
      try {
        module = checked(session.loadModuleFromSource(mapped,'guest','guest.hlsl'), 'parse');
        entry = checked(module.findAndCheckEntryPoint('main',stage === 'vertex' ? 1 : 5), 'entry point');
        composite = checked(session.createCompositeComponentType([module,entry]), 'composition');
        linked = checked(composite.link(), 'link');
        const code = checked(linked.getEntryPointCode(0,0), 'WGSL generation');
        const layout = linked.getLayout(0);
        // Borrowed reflection points inside the compiler program; never delete it.
        const reflection = layout.toJsonObject();
        const result = {id:nextShaderId++,code, reflection, entryPoint:'main'};
        cache.set(key,result);
        return result;
      } finally {
        // Session owns compiler component objects; wrappers own their handles.
        linked?.delete(); composite?.delete(); entry?.delete(); module?.delete(); session.delete();
      }
    },
    clearCache() { cache.clear(); },
    destroy() { cache.clear(); global?.delete(); global = null; },
  };
}
