# Lumix Engine 분리 실험 재현 부록

[심층 연구 본문](LUMIX_ENGINE_COMPARISON.md)의 편집 이력과 리소스 상태 전이 결과를 재현하는 절차입니다.
Lumix의 두 소스 파일에서 필요한 함수만 읽어 임시 C++ 프로그램을 조립합니다.
아래 코드의 줄 번호는 지정한 커밋에만 유효합니다.

## 1. 원본과 대체물의 경계

| 대상 | 원본에서 가져온 부분 | 실험에서 대체한 부분 |
|---|---|---|
| 편집 명령 | [속성 병합](https://github.com/nem0/LumixEngine/blob/b4490031ca9b5e39463a2d86599fec187c60eaff/src/editor/world_editor.cpp#L1252-L1271) | 한 엔티티의 정수 필드 X, Y와 성공하는 setter, 단일 이전 값 |
| 이력 | 같은 파일 2228~2248행과 2907~2957행의 실행, Redo 가능 여부, Undo와 Redo | 컨테이너와 포인터 소유권을 단순화하고 편집기 기반 클래스가 없어 override 표기만 제거 |
| 리소스 | [상태 판정](https://github.com/nem0/LumixEngine/blob/b4490031ca9b5e39463a2d86599fec187c60eaff/src/engine/resource.cpp#L53-L91) | 첫 준비 시도에서 미준비 수를 늘리는 훅과 호출 횟수만 세는 알림 |

명령 객체는 한 입력열이 끝날 때까지 배열에 보존합니다.
스택에서 제거한 객체의 소멸자나 메모리 해제는 검증하지 않습니다.
모든 쓰기는 같은 컴포넌트, 엔티티 및 배열 인덱스를 사용합니다.
그룹과 게임 모드, UI의 작업 종료 처리, 비동기 I/O는 실행하지 않습니다.
리소스 상태의 숫자는 실험용 열거형의 순서입니다.

## 2. 실행 절차

Windows x64의 Visual Studio 개발자 PowerShell에서 Git과 MSVC를 사용했습니다.
[원본 커밋](https://github.com/nem0/LumixEngine/tree/b4490031ca9b5e39463a2d86599fec187c60eaff)의 두 파일을 빈 실험 폴더에 각각 `world_editor.cpp`, `resource.cpp`로 준비합니다.
아래 스크립트는 현재 폴더에 probe.cpp, probe.obj, probe.exe를 생성하므로 기존 파일이 없는 곳에서 실행합니다.
객체 해시는 줄바꿈을 변환하지 않은 원본 기준입니다.

```powershell
$ErrorActionPreference = 'Stop'
if ((git hash-object --no-filters world_editor.cpp) -ne '423a641bd0195063e4d6f06b91fb82e4b2ac8453') { throw 'world_editor.cpp' }
if ((git hash-object --no-filters resource.cpp) -ne '2507e9d3ca2334699269e28c69cbefd6c68caf05') { throw 'resource.cpp' }
$e=Get-Content world_editor.cpp
$r=Get-Content resource.cpp
@'
#include <cstdio>
#include <vector>
#include <string>
#include <cassert>
#include <cstring>
#define ASSERT assert
bool equalStrings(const char*a,const char*b){return !strcmp(a,b);}
template<class T>struct UniquePtr{T*p; T*operator->()const{return p;} T&operator*(){return *p;} void reset(){p=nullptr;} UniquePtr move(){return *this;}};
struct IEditorCommand{virtual bool execute()=0;virtual void undo()=0;virtual bool merge(IEditorCommand&)=0;virtual const char*getType()=0;};
struct SetPropertyCommand:IEditorCommand{
 int m_component_type=1,m_index=0,m_new_value=0,old=0;
 std::vector<int> m_entities{1};std::string m_property_name,m_array;int*dest;
 const char*getType()override{return "int";}
 bool execute()override{*dest=m_new_value;return true;}
 void undo()override{*dest=old;}
'@ | Set-Content probe.cpp
$e[1251..1270] | Add-Content probe.cpp
@'
};
struct Stack:std::vector<UniquePtr<IEditorCommand>>{void emplace(UniquePtr<IEditorCommand> x){push_back(x);}int size()const{return (int)std::vector<UniquePtr<IEditorCommand>>::size();}};
struct Editor{
 Stack m_undo_stack;int m_undo_index=-1,m_game_mode_commands=0;bool m_is_game_mode=false,m_is_world_changed=false;
'@ | Add-Content probe.cpp
($e[2227..2247]+$e[2906..2956]) -replace ' override','' | Add-Content probe.cpp
@'
};
struct Resource{
 enum class State{EMPTY,READY,FAILURE};
 State m_current_state=State::EMPTY,m_desired_state=State::READY;int m_failed_dep_count=0,m_empty_dep_count=0,calls=0;
 struct CB{int n=0;void invoke(State,State,Resource&){n++;}}m_cb;
 void onBeforeReady(){if(++calls==1)++m_empty_dep_count;}
 void checkState();
};
'@ | Add-Content probe.cpp
$r[52..90] | Add-Content probe.cpp
@'
int main(){
 for(int depth=1;depth<=7;depth++){
  int eligible=0, stale=0, affected=0;
  for(int id=0;id<(1<<(depth*2));id++){
   Editor ed;int xy[]={0,0};SetPropertyCommand cmd[7];bool hit=false;
   for(int i=0;i<depth;i++){
    int action=(id>>(2*i))&3;
    if(action==2){ed.undo();continue;}
    if(action==3){ed.redo();continue;}
    bool branch=ed.canRedo();
    auto& c=cmd[i];c.dest=&xy[action];c.old=*c.dest;
    c.m_property_name=action?"Y":"X";c.m_new_value=i+1;
    ed.executeCommand({&c});
    if(branch){
     ++eligible;
     if(ed.canRedo()){++stale;hit=true;}
    }
   }
   if(hit)++affected;
  }
  printf("length=%d eligible=%d stale=%d affected=%d\n",depth,eligible,stale,affected);
 }
 for(int k=0;k<3;k++){
  Editor ed;int xy[]={0,0};SetPropertyCommand cmd[3];
  auto put=[&](int i,int field){auto& c=cmd[i];c.dest=&xy[field];c.old=*c.dest;c.m_property_name=field?"Y":"X";c.m_new_value=i+1;ed.executeCommand({&c});};
  put(0,0);put(1,1);ed.undo();put(2,k==1);if(k==2)ed.undo();
  printf("case%d x=%d y=%d size=%d cursor=%d redo=%d ",k,xy[0],xy[1],ed.m_undo_stack.size(),ed.m_undo_index,ed.canRedo());ed.redo();printf("after=%d,%d\n",xy[0],xy[1]);
 }
 Resource a;a.checkState();printf("waiting=%d callbacks=%d\n",(int)a.m_current_state,a.m_cb.n);a.m_empty_dep_count--;a.checkState();printf("resolved=%d callbacks=%d\n",(int)a.m_current_state,a.m_cb.n);a.m_failed_dep_count++;a.checkState();printf("failed=%d callbacks=%d\n",(int)a.m_current_state,a.m_cb.n);
}
'@ | Add-Content probe.cpp
cl /nologo /EHsc /std:c++20 probe.cpp
if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
& .\probe.exe
```

## 3. 관측 결과

```text
length=1 eligible=0 stale=0 affected=0
length=2 eligible=0 stale=0 affected=0
length=3 eligible=4 stale=0 affected=0
length=4 eligible=40 stale=2 affected=2
length=5 eligible=276 stale=24 affected=22
length=6 eligible=1620 stale=192 affected=168
length=7 eligible=8692 stale=1268 affected=1068
case0 x=3 y=0 size=2 cursor=0 redo=1 after=3,2
case1 x=1 y=3 size=2 cursor=1 redo=0 after=1,3
case2 x=0 y=0 size=2 cursor=-1 redo=1 after=3,0
waiting=0 callbacks=0
resolved=1 callbacks=1
failed=2 callbacks=2
```

- 각 id를 두 비트씩 읽어 X 쓰기, Y 쓰기, Undo, Redo 중 하나를 고릅니다.
  길이 d마다 4의 d제곱 개 입력열을 검사합니다.
- eligible은 직전 Redo가 가능했던 쓰기 수이고 stale은 그 직후에도 Redo가 가능한 횟수입니다.
  affected는 같은 입력열에서 여러 번 발생해도 한 번으로 셉니다.
- case0은 앞 명령과 병합하는 쓰기, case1은 병합하지 않는 쓰기, case2는 병합 후 한 번 더 되돌리는 경우입니다.
  after는 마지막 Redo를 호출한 뒤의 두 필드 값입니다.
- waiting, resolved, failed는 한 리소스를 차례로 진행한 결과입니다.
  훅이 새 의존성을 발견한 직후에는 준비 알림이 없어야 한다는 가설을 확인했습니다.
