# libSceAgcDriver

## add Functional

- [Idle staging shadows](../../../core/libs/prx/libSceAgcDriver/Graphics/src/ShaderResources.cpp) (libSceAgcDriver) - once the live staging shadows pass three quarters of their bound (`APS5_STAGING_SHADOW_MAX_MIB`), an insert into the shader-resource cache drops the least recently used builds that hold a shadow and were not used for two seconds, until the cached shadows are back under that share. The two seconds and the three quarters are choices, not measured optima. A scene whose builds of the last two seconds need more than the bound still has shadows refused, and a build whose shadow was refused stays bound in place until it leaves the cache, also when there is room again.
