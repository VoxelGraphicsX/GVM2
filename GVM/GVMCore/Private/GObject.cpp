#include "GObject.hpp"
#include "../Public/GAbstractRenderer.hpp"

GVM::Core::AbstractRendererImpl::AbstractRendererImpl() = default;
GVM::Core::AbstractRendererImpl::~AbstractRendererImpl() = default;

void GVM::Core::UObject::AddRef()
{
    mRefCount++;
}

void GVM::Core::UObject::Release()
{
    if (--mRefCount == 0)
    {
        delete this;
    }
}
