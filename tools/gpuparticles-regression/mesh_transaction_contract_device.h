#pragma once
// Fixture-only COM ABI observation on this test's WARP objects. No production substitution:
// all successful calls forward to the original method with the exact original COM identity.
// ID3D11Device (43 slots), ID3D11DeviceContext (115 slots), Windows SDK D3D11 ABI.
struct TransactionDeviceObservation {
 ID3D11Device* device;ID3D11DeviceContext* context;void** deviceOriginal;void** contextOriginal;
 std::array<void*,43> deviceTable;std::array<void*,115> contextTable;
 uint64_t bufferBytes=0,textureBytes=0;unsigned buffers=0,textures=0,updates=0,queries=0;bool failQuery=false,holdCompletion=false;
 static inline TransactionDeviceObservation* active=nullptr;
 using BufferCall=HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*,const D3D11_BUFFER_DESC*,const D3D11_SUBRESOURCE_DATA*,ID3D11Buffer**);
 using TextureCall=HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*,const D3D11_TEXTURE2D_DESC*,const D3D11_SUBRESOURCE_DATA*,ID3D11Texture2D**);
 using QueryCall=HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*,const D3D11_QUERY_DESC*,ID3D11Query**);
 using GetDataCall=HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Asynchronous*,void*,UINT,UINT);
 static HRESULT STDMETHODCALLTYPE GetData(ID3D11DeviceContext* c,ID3D11Asynchronous* query,void* data,UINT bytes,UINT flags){auto& o=*active;*reinterpret_cast<void***>(c)=o.contextOriginal;const auto result=reinterpret_cast<GetDataCall>(o.contextOriginal[29])(c,query,data,bytes,flags);*reinterpret_cast<void***>(c)=o.contextTable.data();return o.holdCompletion&&result==S_OK?S_FALSE:result;} // Withhold completion only; never synthesize it.
 using UpdateCall=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Resource*,UINT,const D3D11_BOX*,const void*,UINT,UINT);
 static HRESULT STDMETHODCALLTYPE Buffer(ID3D11Device* d,const D3D11_BUFFER_DESC* desc,const D3D11_SUBRESOURCE_DATA* initial,ID3D11Buffer** out){auto& o=*active;*reinterpret_cast<void***>(d)=o.deviceOriginal;auto result=reinterpret_cast<BufferCall>(o.deviceOriginal[3])(d,desc,initial,out);*reinterpret_cast<void***>(d)=o.deviceTable.data();if(SUCCEEDED(result)&&out&&*out){++o.buffers;o.bufferBytes+=desc->ByteWidth;}return result;}
 static HRESULT STDMETHODCALLTYPE Texture(ID3D11Device* d,const D3D11_TEXTURE2D_DESC* desc,const D3D11_SUBRESOURCE_DATA* initial,ID3D11Texture2D** out){auto& o=*active;*reinterpret_cast<void***>(d)=o.deviceOriginal;auto result=reinterpret_cast<TextureCall>(o.deviceOriginal[5])(d,desc,initial,out);*reinterpret_cast<void***>(d)=o.deviceTable.data();if(SUCCEEDED(result)&&out&&*out){++o.textures;uint64_t bytes=0;for(unsigned mip=0;mip<desc->MipLevels;++mip)bytes+=uint64_t(std::max(1u,desc->Width>>mip))*std::max(1u,desc->Height>>mip)*4*desc->ArraySize;o.textureBytes+=bytes;}return result;}
 static HRESULT STDMETHODCALLTYPE Query(ID3D11Device* d,const D3D11_QUERY_DESC* desc,ID3D11Query** out){auto& o=*active;++o.queries;if(o.failQuery){if(out)*out=nullptr;return E_OUTOFMEMORY;}*reinterpret_cast<void***>(d)=o.deviceOriginal;const auto result=reinterpret_cast<QueryCall>(o.deviceOriginal[24])(d,desc,out);*reinterpret_cast<void***>(d)=o.deviceTable.data();return result;}
 static void STDMETHODCALLTYPE Update(ID3D11DeviceContext* c,ID3D11Resource* resource,UINT index,const D3D11_BOX* box,const void* data,UINT row,UINT depth){auto& o=*active;++o.updates;*reinterpret_cast<void***>(c)=o.contextOriginal;reinterpret_cast<UpdateCall>(o.contextOriginal[48])(c,resource,index,box,data,row,depth);*reinterpret_cast<void***>(c)=o.contextTable.data();}
 TransactionDeviceObservation(ID3D11Device* d,ID3D11DeviceContext* c):device(d),context(c),deviceOriginal(*reinterpret_cast<void***>(d)),contextOriginal(*reinterpret_cast<void***>(c)){
  if(active)throw std::runtime_error("single observation owner required");std::copy_n(deviceOriginal,deviceTable.size(),deviceTable.begin());std::copy_n(contextOriginal,contextTable.size(),contextTable.begin());deviceTable[3]=reinterpret_cast<void*>(&Buffer);deviceTable[5]=reinterpret_cast<void*>(&Texture);deviceTable[24]=reinterpret_cast<void*>(&Query);contextTable[29]=reinterpret_cast<void*>(&GetData);contextTable[48]=reinterpret_cast<void*>(&Update);active=this;*reinterpret_cast<void***>(device)=deviceTable.data();*reinterpret_cast<void***>(context)=contextTable.data();
 }
 ~TransactionDeviceObservation(){*reinterpret_cast<void***>(device)=deviceOriginal;*reinterpret_cast<void***>(context)=contextOriginal;active=nullptr;}
};
