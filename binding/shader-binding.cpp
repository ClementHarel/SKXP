/*
** shader-binding.cpp
**
** Senarium fork: Ruby side of custom shaders.
**
**   sh = Shader.new(glsl_fragment_source)   # raises with the GL log on error
**   sh.set(:name, 1.5)                      # float / int / bool uniform
**   sh.set(:name, [x, y])                   # vec2..vec4, arrays of them (flat or nested)
**   sh.set(:name, Color.new(...))           # vec4 0..1
**   sh.set(:name, bitmap)                   # sampler2D (units 1..7)
**   sh[:name] = value                       # same as set
**   sh.time / sh.time = seconds             # default: seconds since creation
**   sprite.shader = sh / viewport.shader = sh / ... = nil
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
*/

#include "binding-types.h"
#include "binding-util.h"
#include "sharedstate.h"
#include "customshader.h"
#include "bitmap.h"
#include "etc.h"
#include "sprite.h"
#include "viewport.h"
#include "exception.h"

#include <string>
#include <vector>

DEF_TYPE_CUSTOMNAME(CustomShader, "Shader");

static std::string uniformName(VALUE name)
{
	if (rb_type(name) == RUBY_T_SYMBOL)
		return std::string(rb_id2name(SYM2ID(name)));
	VALUE s = name;
	return std::string(StringValueCStr(s));
}

static void collectFloats(VALUE v, std::vector<float> &out)
{
	switch (rb_type(v))
	{
	case RUBY_T_FLOAT:
	case RUBY_T_FIXNUM:
	case RUBY_T_BIGNUM:
		out.push_back((float)NUM2DBL(v));
		return;
	case RUBY_T_TRUE:
		out.push_back(1.f);
		return;
	case RUBY_T_FALSE:
		out.push_back(0.f);
		return;
	case RUBY_T_ARRAY:
		for (long i = 0; i < RARRAY_LEN(v); ++i)
			collectFloats(rb_ary_entry(v, i), out);
		return;
	default:
		break;
	}

	if (rb_typeddata_is_kind_of(v, &ColorType))
	{
		Color *c = getPrivateData<Color>(v);
		out.push_back((float)(c->getRed() / 255.0));
		out.push_back((float)(c->getGreen() / 255.0));
		out.push_back((float)(c->getBlue() / 255.0));
		out.push_back((float)(c->getAlpha() / 255.0));
		return;
	}
	if (rb_typeddata_is_kind_of(v, &ToneType))
	{
		Tone *t = getPrivateData<Tone>(v);
		out.push_back((float)(t->getRed() / 255.0));
		out.push_back((float)(t->getGreen() / 255.0));
		out.push_back((float)(t->getBlue() / 255.0));
		out.push_back((float)(t->getGray() / 255.0));
		return;
	}
	rb_raise(rb_eTypeError, "Shader#set: unsupported value (%s)", rb_obj_classname(v));
}

RB_METHOD_GUARD(shaderInitialize)
{
	VALUE src;
	rb_scan_args(argc, argv, "1", &src);
	VALUE s = src;
	StringValue(s);
	std::string source(RSTRING_PTR(s), RSTRING_LEN(s));

	CustomShader *sh = 0;
	GFX_GUARD_EXC(sh = new CustomShader(source);)
	setPrivateData(self, sh);
	rb_iv_set(self, "@__textures", rb_hash_new());
	return self;
}
RB_METHOD_GUARD_END

RB_METHOD_GUARD(shaderSet)
{
	VALUE name, val;
	rb_scan_args(argc, argv, "2", &name, &val);
	CustomShader *sh = getPrivateData<CustomShader>(self);
	std::string n = uniformName(name);
	VALUE texs = rb_iv_get(self, "@__textures");
	VALUE key = rb_str_new_cstr(n.c_str());

	if (NIL_P(val))
	{
		sh->clearTexture(n);
		if (!NIL_P(texs))
			rb_hash_delete(texs, key);
	}
	else if (rb_typeddata_is_kind_of(val, &BitmapType))
	{
		Bitmap *b = getPrivateData<Bitmap>(val);
		sh->setTexture(n, b);
		if (!NIL_P(texs))
			rb_hash_aset(texs, key, val); /* keep the bitmap alive */
	}
	else
	{
		std::vector<float> f;
		collectFloats(val, f);
		sh->setFloats(n, f);
	}
	return val;
}
RB_METHOD_GUARD_END

RB_METHOD_GUARD(shaderGetTime)
{
	RB_UNUSED_PARAM;
	CustomShader *sh = getPrivateData<CustomShader>(self);
	return rb_float_new(sh->getTime());
}
RB_METHOD_GUARD_END

RB_METHOD_GUARD(shaderSetTime)
{
	rb_check_argc(argc, 1);
	CustomShader *sh = getPrivateData<CustomShader>(self);
	sh->setTime((float)NUM2DBL(argv[0]));
	return argv[0];
}
RB_METHOD_GUARD_END

RB_METHOD(shaderSupported)
{
	RB_UNUSED_PARAM;
	return Qtrue;
}

/* ---- Sprite#shader, Viewport#shader */

template <class C>
static VALUE elementGetShader(int argc, VALUE *argv, VALUE self)
{
	RB_UNUSED_PARAM;
	return rb_iv_get(self, "@__shader");
}

template <class C>
static VALUE elementSetShader(int argc, VALUE *argv, VALUE self)
{
	rb_check_argc(argc, 1);
	VALUE v = argv[0];
	C *e = getPrivateData<C>(self);
	CustomShader *sh = NIL_P(v) ? 0 : getPrivateDataCheck<CustomShader>(v, CustomShaderType);
	try
	{
		GFX_GUARD_EXC(e->setCustomShader(sh);)
	}
	catch (const Exception &exc)
	{
		raiseRbExc(new Exception(exc));
	}
	rb_iv_set(self, "@__shader", v); /* keep the shader alive while attached */
	return v;
}

void shaderBindingInit()
{
	VALUE klass = rb_define_class("Shader", rb_cObject);
	rb_define_alloc_func(klass, classAllocate<&CustomShaderType>);

	_rb_define_method(klass, "initialize", shaderInitialize);
	_rb_define_method(klass, "set", shaderSet);
	_rb_define_method(klass, "[]=", shaderSet);
	_rb_define_method(klass, "time", shaderGetTime);
	_rb_define_method(klass, "time=", shaderSetTime);
	rb_define_class_method(klass, "supported?", shaderSupported);

	VALUE sprite = rb_const_get(rb_cObject, rb_intern("Sprite"));
	_rb_define_method(sprite, "shader", elementGetShader<Sprite>);
	_rb_define_method(sprite, "shader=", elementSetShader<Sprite>);

	VALUE viewport = rb_const_get(rb_cObject, rb_intern("Viewport"));
	_rb_define_method(viewport, "shader", elementGetShader<Viewport>);
	_rb_define_method(viewport, "shader=", elementSetShader<Viewport>);
}
