// Loads the built CLAP the way a host finds it and checks that it announces
// exactly one plugin with the expected identity. It does not create the plugin:
// that needs a full host, which the VST3 test already covers for the shared code.
//
// usage: ClapLoadTest <path to CapsuleScope.clap>

#include <clap/clap.h>

#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
 #include <windows.h>
#else
 #include <dlfcn.h>
#endif

static const clap_plugin_entry* findEntry (const std::string& path)
{
   #if defined(_WIN32)
    if (auto* library = LoadLibraryA (path.c_str()))
        return reinterpret_cast<const clap_plugin_entry*> (
            reinterpret_cast<void*> (GetProcAddress (library, "clap_entry")));
    return nullptr;
   #else
    // On macOS a CLAP is a bundle; the code is inside it.
   #if defined(__APPLE__)
    const auto binary = path + "/Contents/MacOS/CapsuleScope";
   #else
    const auto binary = path;
   #endif
    if (auto* library = dlopen (binary.c_str(), RTLD_NOW | RTLD_LOCAL))
        return static_cast<const clap_plugin_entry*> (dlsym (library, "clap_entry"));
    std::printf ("FAIL: %s\n", dlerror());
    return nullptr;
   #endif
}

int main (int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf ("usage: ClapLoadTest <path to .clap>\n");
        return 2;
    }

    const std::string path = argv[1];
    const auto* entry = findEntry (path);
    if (entry == nullptr)
    {
        std::printf ("FAIL: %s has no clap_entry\n", path.c_str());
        return 1;
    }
    if (! clap_version_is_compatible (entry->clap_version) || ! entry->init (path.c_str()))
    {
        std::printf ("FAIL: the entry point refused to start\n");
        return 1;
    }

    const auto* factory = static_cast<const clap_plugin_factory*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr || factory->get_plugin_count (factory) != 1)
    {
        std::printf ("FAIL: expected exactly one plugin in the file\n");
        return 1;
    }

    const auto* descriptor = factory->get_plugin_descriptor (factory, 0);
    if (descriptor == nullptr
        || std::strcmp (descriptor->id, "org.soundplugin.capsulescope") != 0
        || std::strcmp (descriptor->name, "CapsuleScope") != 0)
    {
        std::printf ("FAIL: unexpected plugin identity\n");
        return 1;
    }

    std::printf ("OK: %s %s (%s)\n", descriptor->name, descriptor->version, descriptor->id);
    entry->deinit();
    return 0;
}
