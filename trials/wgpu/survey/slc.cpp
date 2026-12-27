// slc <out dir> <targets,comma> < entries.tsv ; writes one file per entry and target and a results table
#include <slang.h>
#include <slang-com-ptr.h>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <cstring>
using namespace slang; using Slang::ComPtr;
static std::string Txt(IBlob*b){return b?std::string((const char*)b->getBufferPointer(),b->getBufferSize()):"";}
int main(int c,char**v){
  std::string outDir=v[1], tg=v[2]; std::vector<std::string> inc, defs; for(int i=3;i<c;i++){ if(!strncmp(v[i],"-D",2)) defs.push_back(v[i]+2); else inc.push_back(v[i]); }
  ComPtr<IGlobalSession> g; SlangGlobalSessionDesc gd{}; slang::createGlobalSession(&gd,g.writeRef());
  std::vector<std::string> lines; std::string l; while(std::getline(std::cin,l)) lines.push_back(l);
  std::stringstream ts(tg); std::string t; int bad=0;
  while(std::getline(ts,t,',')){
    for(auto&ln:lines){
      std::stringstream s(ln); std::string ray,path,entry,stage,dbg; std::getline(s,ray,'\t');std::getline(s,path,'\t');std::getline(s,entry,'\t');std::getline(s,stage,'\t');std::getline(s,dbg,'\t');
      TargetDesc td{}; std::vector<CompilerOptionEntry> o;
      auto add=[&](CompilerOptionName n,int val){CompilerOptionEntry e{};e.name=n;e.value.kind=CompilerOptionValueKind::Int;e.value.intValue0=val;o.push_back(e);};
      if(t=="spirv"){td.format=SLANG_SPIRV;td.profile=g->findProfile("spirv_1_5");td.forceGLSLScalarBufferLayout=true;add(CompilerOptionName::VulkanUseEntryPointName,1);add(CompilerOptionName::EmitSpirvDirectly,1);}
      if(t=="wgsl"){td.format=SLANG_WGSL;}
      if(t=="metal"){td.format=SLANG_METAL;}
      td.compilerOptionEntries=o.data();td.compilerOptionEntryCount=o.size();
      SessionDesc sd{};sd.targets=&td;sd.targetCount=1;sd.defaultMatrixLayoutMode=SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
      std::string dir=path.substr(0,path.rfind('/')); std::vector<const char*> sp{dir.c_str()}; for(auto&i:inc) sp.push_back(i.c_str());
      sd.searchPaths=sp.data();sd.searchPathCount=sp.size();
      std::vector<PreprocessorMacroDesc> md; for(auto&d:defs) md.push_back({d.c_str(),"1"}); sd.preprocessorMacros=md.data(); sd.preprocessorMacroCount=md.size();
      ComPtr<ISession> ss; g->createSession(sd,ss.writeRef());
      std::ifstream f(path); std::stringstream src; src<<f.rdbuf();
      std::string diag, mod=path.substr(path.rfind('/')+1); mod=mod.substr(0,mod.find('.'));
      ComPtr<IBlob> d; IModule*m=ss->loadModuleFromSourceString(mod.c_str(),path.c_str(),src.str().c_str(),d.writeRef()); if(!m)diag+=Txt(d);
      bool ok=false;
      if(m){ComPtr<IEntryPoint> e; d=nullptr; SlangStage st=stage=="Vertex"?SLANG_STAGE_VERTEX:stage=="Fragment"?SLANG_STAGE_FRAGMENT:SLANG_STAGE_COMPUTE;
        if(SLANG_SUCCEEDED(m->findAndCheckEntryPoint(entry.c_str(),st,e.writeRef(),d.writeRef()))){
          IComponentType*cs[]={m,e.get()};ComPtr<IComponentType> co,li;d=nullptr;ss->createCompositeComponentType(cs,2,co.writeRef(),d.writeRef());
          if(co){d=nullptr;co->link(li.writeRef(),d.writeRef());diag+=li?"":Txt(d);if(li){ComPtr<IBlob> code;d=nullptr;ok=SLANG_SUCCEEDED(li->getEntryPointCode(0,0,code.writeRef(),d.writeRef()))&&code;if(!ok)diag+=Txt(d);
            else{std::ofstream of(outDir+"/"+dbg+"."+(t=="spirv"?"spv":t),std::ios::binary);of.write((const char*)code->getBufferPointer(),code->getBufferSize());}}}
        } else diag+=Txt(d);}
      std::string one; for(char ch:diag) one+=ch=='\n'?' ':ch; if(!ok)bad++;
      printf("%s\t%s\t%s\t%s\n",t.c_str(),dbg.c_str(),ok?"ok":"FAIL",one.substr(0,600).c_str());fflush(stdout);
    }}
  fprintf(stderr,"%d failed\n",bad);
}
