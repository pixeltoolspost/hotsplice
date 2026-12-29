// SPDX-License-Identifier: GPL-3.0-only
#include "platform.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace patch::platform;

int main(int argc,char** argv) {
    if (argc!=3) return 2;
    const auto root=std::filesystem::path(argv[1]);
    if (!std::filesystem::create_directory(root)) return 2;
    Directory directory(root);
    const std::string name="candidate";
    const auto operation=std::string_view(argv[2]);
    if (operation=="valid") {
        {
            UniqueHandle probe(directory.create("probe",false));
            if (probe.get()==invalid_handle) return 2;
            directory.remember_public_permissions(probe.get());
            if (!directory.remove_if_owned("probe",probe.get())) return 1;
        }
        directory.begin_staging();
        UniqueHandle owner(directory.create(name,true));
        if (owner.get()==invalid_handle) return 2;
        directory.make_public(owner.get(),{});
        if (!directory.rename_exclusive(name,"final",owner.get(),"publish")) return 1;
        return directory.exists("final") ? 0 : 1;
    }
    UniqueHandle owner(directory.create(name,true));
    if (owner.get()==invalid_handle) return 2;
    std::filesystem::rename(root/name,root/"retained-original");
    UniqueHandle replacement(directory.create(name,true));
    if (replacement.get()==invalid_handle || file_info(owner.get()).same_file(file_info(replacement.get()))) return 2;
    if (operation=="cleanup") {
        if (!directory.remove_if_owned(name,owner.get()) && directory.exists(name)) return 0;
        std::cerr<<"Cleanup removed a different file.\n";
        return 1;
    }
    if (operation!="publish") return 2;
    bool refused=false;
    try { refused=!directory.rename_exclusive(name,"final",owner.get(),"publish"); }
    catch (const std::runtime_error&) { refused=true; }
    if (refused && !directory.exists("final") && directory.exists(name)) return 0;
    std::cerr<<"Publication accepted the stale entry.\n";
    return 1;
}
