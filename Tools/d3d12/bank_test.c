/* bank_test: every container of the Direct3D 12 shader bank
 * (Common/GPU/D3D12/D3D12ShaderBank.h) becomes a pipeline state on a
 * Direct3D 12 device: each pixel shader with a vertex shader of its family,
 * each vertex shader's container with a pixel shader that reads what it was
 * translated for, each compute shader alone. Prints what was refused and
 * exits 1 if anything was.
 *
 * Windows (MinGW); Tools/d3d12/bank_test.sh builds and runs it under wine on
 * vkd3d-proton. That is no proof for Windows' own runtime, which checks more.
 * C89. Test tool only. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <string.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"

static ID3D12Device *device;
static ID3D12RootSignature *root;
static unsigned made, refused, skipped;
static int native16;

static unsigned word(const unsigned char *p)
{
   return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
}

/* A container's feature flags (its SFI0 part). */
#define FEATURE_NATIVE_16BIT 0x40000u
static unsigned features_of(const unsigned char *c, unsigned size)
{
   unsigned parts = word(c + 28), i;
   for (i = 0; i < parts; i++)
   {
      unsigned at = word(c + 32 + 4 * i);
      if (at + 12 <= size && !memcmp(c + at, "SFI0", 4))
         return word(c + at + 8);
   }
   return 0;
}

/* The vertex attributes a container reads: TEXCOORD n is location n. */
static unsigned inputs_of(const unsigned char *c, unsigned size, D3D12_INPUT_ELEMENT_DESC *out)
{
   unsigned parts = word(c + 28), i, n = 0;
   for (i = 0; i < parts; i++)
   {
      unsigned at = word(c + 32 + 4 * i), k;
      const unsigned char *p = c + at + 8;
      if (at + 8 > size || memcmp(c + at, "ISG1", 4))
         continue;
      for (k = 0; k < word(p) && n < 16; k++)
      {
         const unsigned char *e = p + 8 + k * 32;
         memset(&out[n], 0, sizeof(out[n]));
         out[n].SemanticName = (const char *)p + word(e + 4);
         out[n].SemanticIndex = word(e + 8);
         out[n].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
         out[n].AlignedByteOffset = n * 16;
         out[n].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
         n++;
      }
   }
   return n;
}

static void graphics(unsigned vs, unsigned ps, const char *what)
{
   D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
   D3D12_INPUT_ELEMENT_DESC elements[16];
   ID3D12PipelineState *pso = NULL;
   size_t vs_size = 0, ps_size = 0;
   const d3d12_bank_entry_t *pixel = d3d12_bank_entry(ps);
   const void *v = d3d12_bank_container(vs, pixel->mask[0], &vs_size);
   const void *p = d3d12_bank_container(ps, 0, &ps_size);
   HRESULT hr;
   if (!v || !p)
   {
      printf("REFUSED %s vs %u ps %u: no container\n", what, vs, ps);
      refused++;
      return;
   }
   memset(&d, 0, sizeof(d));
   d.pRootSignature = root;
   d.VS.pShaderBytecode = v;
   d.VS.BytecodeLength = vs_size;
   d.PS.pShaderBytecode = p;
   d.PS.BytecodeLength = ps_size;
   d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
   d.SampleMask = 0xffffffffu;
   d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
   d.RasterizerState.DepthClipEnable = TRUE;
   d.DepthStencilState.DepthEnable = TRUE;
   d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
   d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
   d.InputLayout.pInputElementDescs = elements;
   d.InputLayout.NumElements = inputs_of((const unsigned char *)v, (unsigned)vs_size, elements);
   d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   d.NumRenderTargets = 1;
   d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   d.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
   d.SampleDesc.Count = 1;
   hr = ID3D12Device_CreateGraphicsPipelineState(device, &d, &IID_ID3D12PipelineState, (void **)&pso);
   if (FAILED(hr) || !pso)
   {
      printf("REFUSED %s vs %u ps %u: %08lx\n", what, vs, ps, (unsigned long)hr);
      refused++;
      return;
   }
   ID3D12PipelineState_Release(pso);
   made++;
}

static void compute(unsigned index)
{
   D3D12_COMPUTE_PIPELINE_STATE_DESC d;
   ID3D12PipelineState *pso = NULL;
   size_t size = 0;
   HRESULT hr;
   memset(&d, 0, sizeof(d));
   d.pRootSignature = root;
   d.CS.pShaderBytecode = d3d12_bank_container(index, 0, &size);
   d.CS.BytecodeLength = size;
   hr = ID3D12Device_CreateComputePipelineState(device, &d, &IID_ID3D12PipelineState, (void **)&pso);
   if ((FAILED(hr) || !pso) && !native16
         && (features_of((const unsigned char *)d.CS.pShaderBytecode, (unsigned)size) & FEATURE_NATIVE_16BIT))
   {
      /* (a texture scaler that computes in 16 bits: not for this device) */
      skipped++;
      return;
   }
   if (FAILED(hr) || !pso)
   {
      printf("REFUSED compute %u: %08lx\n", index, (unsigned long)hr);
      refused++;
      return;
   }
   ID3D12PipelineState_Release(pso);
   made++;
}

/* A signature with room for whatever a module binds: tables of sixteen of each
 * kind in space 0, the constant block of space 2 and the push constants of
 * space 30. */
static int make_root(void)
{
   static const D3D12_DESCRIPTOR_RANGE_TYPE kinds[4] = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
      D3D12_DESCRIPTOR_RANGE_TYPE_CBV, D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER
   };
   D3D12_DESCRIPTOR_RANGE ranges[4];
   D3D12_ROOT_PARAMETER params[6];
   D3D12_ROOT_SIGNATURE_DESC desc;
   ID3DBlob *blob = NULL, *error = NULL;
   unsigned i;
   HRESULT hr;
   memset(ranges, 0, sizeof(ranges));
   memset(params, 0, sizeof(params));
   for (i = 0; i < 4; i++)
   {
      ranges[i].RangeType = kinds[i];
      ranges[i].NumDescriptors = 16;
      params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[i].DescriptorTable.NumDescriptorRanges = 1;
      params[i].DescriptorTable.pDescriptorRanges = &ranges[i];
   }
   /* (a constant buffer view: vkd3d-proton cannot index root constants as the
    * lowered modules index their words) */
   params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
   params[4].Descriptor.RegisterSpace = 2;
   /* ...and a module's push constants, register b0 of space 30 */
   params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
   params[5].Descriptor.RegisterSpace = 30;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 6;
   desc.pParameters = params;
   desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
   hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
   if (FAILED(hr))
      return 0;
   hr = ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
         ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&root);
   ID3D10Blob_Release(blob);
   return SUCCEEDED(hr);
}

int main(void)
{
   unsigned i, k, count;
   if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
   {
      printf("no Direct3D 12 device\n");
      return 2;
   }
   {
      D3D12_FEATURE_DATA_D3D12_OPTIONS4 options;
      memset(&options, 0, sizeof(options));
      if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS4, &options, sizeof(options))))
         native16 = options.Native16BitShaderOpsSupported != 0;
   }
   if (!make_root() || !d3d12_bank_open())
   {
      printf("no root signature or no bank\n");
      return 2;
   }
   count = d3d12_bank_count();
   for (i = 0; i < count; i++)
   {
      const d3d12_bank_entry_t *e = d3d12_bank_entry(i);
      if (!e->count)
         continue;
      if (e->stage == D3D12_BANK_STAGE_COMPUTE)
         compute(i);
      else if (e->stage == D3D12_BANK_STAGE_PIXEL)
      {
         /* with the first vertex shader of its family */
         for (k = 0; k < count; k++)
            if (d3d12_bank_entry(k)->stage == D3D12_BANK_STAGE_VERTEX && d3d12_bank_entry(k)->count
                  && d3d12_bank_entry(k)->family == e->family)
               break;
         graphics(k, i, "pixel");
      }
      else
      {
         /* each of its containers with a pixel shader that reads that much */
         unsigned m;
         for (m = 0; m < e->count; m++)
         {
            for (k = 0; k < count; k++)
               if (d3d12_bank_entry(k)->stage == D3D12_BANK_STAGE_PIXEL && d3d12_bank_entry(k)->count
                     && d3d12_bank_entry(k)->family == e->family && d3d12_bank_entry(k)->mask[0] == e->mask[m])
                  break;
            graphics(i, k, "vertex");
         }
      }
   }
   printf("%u pipeline states made, %u refused, %u need 16-bit operations the device has not\n", made, refused, skipped);
   return refused ? 1 : 0;
}
