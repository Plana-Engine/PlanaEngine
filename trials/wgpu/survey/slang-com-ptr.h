#pragma once
#include <cstddef>
namespace Slang{template<class T>struct ComPtr{T*p=nullptr;ComPtr(){}ComPtr(std::nullptr_t){}ComPtr(const ComPtr&o):p(o.p){if(p)p->addRef();}~ComPtr(){if(p)p->release();}
ComPtr&operator=(std::nullptr_t){if(p)p->release();p=nullptr;return*this;}T**writeRef(){*this=nullptr;return&p;}T*get()const{return p;}T*operator->()const{return p;}operator T*()const{return p;}};}
