// SPDX-License-Identifier: GPL-3.0-only
// Runs one MXF verification layer alone: mxf_checks bytes|decode MASTER DONOR OUTPUT FIRST END DONOR_FIRST
// Passing consistently altered masters and outputs shows what each layer catches by itself.
#include "../src/engine.hpp"
#include "../src/internal.hpp"
#include "../src/mxf.hpp"
#include "../src/mxf_verify.hpp"
#include <cstdlib>
#include <iostream>

int main(int argc,char** argv) {
    if (argc!=8) return 2;
    try {
        const hotsplice_request_v1 request{};
        const patch::Callbacks callbacks{request};
        const patch::File master(argv[2]),donor(argv[3]),output(argv[4]);
        const patch::Range range{std::strtoull(argv[5],nullptr,10),std::strtoull(argv[6],nullptr,10),
                                 std::strtoull(argv[7],nullptr,10)};
        const std::string_view layer=argv[1];
        if (layer=="bytes") patch::verify_mxf_picture(master,donor,output,range,callbacks);
        else if (layer=="decode") {
            const patch::Movie m(master,callbacks),d(donor,callbacks),o(output,callbacks);
            patch::independent_verify_mxf(m,d,o,range,{0,m.tracks[patch::Video].samples},{},callbacks);
        } else return 2;
        std::cout<<"accepted\n";
        return 0;
    } catch (const std::exception& error) {
        std::cout<<error.what()<<'\n';
        return 1;
    }
}
