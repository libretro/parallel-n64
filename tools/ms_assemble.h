/* Microsoft's own word on Direct3D 9 tokens, for the shader tests. Windows
 * holds every shader to rules that neither DXVK nor Wine looks at, and
 * CreatePixelShader fails there for one that breaks any. The assembler of
 * d3dcompiler_47.dll goes by the same rules: D3DCOMPILER_DLL names one. */
#ifndef MS_ASSEMBLE_H
#define MS_ASSEMBLE_H

#include <windows.h>
#include <d3dcommon.h>
#include <d3d10.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef HRESULT (WINAPI *ms_assemble_t)(const void*, SIZE_T, const char*, const void*, void*, UINT, ID3DBlob**, ID3DBlob**);
typedef HRESULT (WINAPI *ms_disassemble_t)(const void*, SIZE_T, UINT, const char*, ID3DBlob**);
static ms_assemble_t    ms_assemble_;
static ms_disassemble_t ms_disassemble_;
static unsigned         ms_assembled_;

/* 0 where one is named and cannot be had */
static int ms_open(void)
{
   HMODULE h;
   if (!getenv("D3DCOMPILER_DLL"))
      return 1;
   if ((h = LoadLibraryA(getenv("D3DCOMPILER_DLL"))) != NULL)
   {
      *(FARPROC*)&ms_assemble_    = GetProcAddress(h, "D3DAssemble");
      *(FARPROC*)&ms_disassemble_ = GetProcAddress(h, "D3DDisassemble");
   }
   if (ms_assemble_ && ms_disassemble_)
      return 1;
   printf("FAIL no assembler in D3DCOMPILER_DLL\n");
   return 0;
}

/* What is wrong with the tokens; NULL for nothing, or with none named.
 * Their disassembly has every rule they could break in it but what they are
 * after: so assembled again they are to be the same. */
static const char *ms_takes(const void *tokens, size_t size)
{
   static char why[600];
   ID3DBlob *text = NULL, *again = NULL, *errors = NULL;
   const char *bad = NULL;
   HRESULT hr;
   if (!ms_assemble_)
      return NULL;
   if (FAILED(ms_disassemble_(tokens, size, 0, NULL, &text)))
      return "Microsoft's disassembler refused it";
   {
      const char *t = (const char*)ID3D10Blob_GetBufferPointer(text);
      hr = ms_assemble_(t, strlen(t), "shader", NULL, NULL, 0, &again, &errors);
   }
   if (FAILED(hr))
   {
      sprintf(why, "Microsoft's validator: %.550s", errors ? (const char*)ID3D10Blob_GetBufferPointer(errors) : "refused");
      bad = why;
      if (getenv("MS_ASSEMBLE_SHOW"))
         printf("%s\n", (const char*)ID3D10Blob_GetBufferPointer(text));
   }
   else
   {
      /* (a number is printed in fewer digits than it has) */
      const uint32_t *a = (const uint32_t*)ID3D10Blob_GetBufferPointer(again), *b = (const uint32_t*)tokens;
      size_t n = ID3D10Blob_GetBufferSize(again) / 4, i;
      for (i = 0; i < n && n == size / 4; i++)
         if ((b[i] & 0xffffu) == 81 && (b[i] >> 24) == 5)
            i += 5;
         else if (a[i] != b[i])
            break;
      if (i < n)
         bad = "Microsoft's assembler makes other tokens of its disassembly";
      ms_assembled_++;
   }
   if (text)
      ID3D10Blob_Release(text);
   if (again)
      ID3D10Blob_Release(again);
   if (errors)
      ID3D10Blob_Release(errors);
   return bad;
}
#endif
