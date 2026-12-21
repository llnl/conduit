// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: t_relay_io_basic.cpp
///
//-----------------------------------------------------------------------------

#include "conduit_relay.hpp"
#include <iostream>
#include "gtest/gtest.h"

using namespace conduit;
using namespace conduit::relay;
using namespace conduit::utils;

//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, basic_bin)
{
    uint32 a_val = 20;
    uint32 b_val = 8;
    uint32 c_val = 13;

    Node n;
    n["a"] = a_val;
    n["b"] = b_val;
    n["c"] = c_val;

    EXPECT_EQ(n["a"].as_uint32(), a_val);
    EXPECT_EQ(n["b"].as_uint32(), b_val);
    EXPECT_EQ(n["c"].as_uint32(), c_val);
    

    io::save(n, "test_conduit_relay_io_dump.conduit_bin");

    Node n_load;
    io::load("test_conduit_relay_io_dump.conduit_bin",n_load);
    
    EXPECT_EQ(n_load["a"].as_uint32(), a_val);
    EXPECT_EQ(n_load["b"].as_uint32(), b_val);
    EXPECT_EQ(n_load["c"].as_uint32(), c_val);
}

//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, json)
{
    uint32 a_val = 20;
    uint32 b_val = 8;
    uint32 c_val = 13;

    Node n;
    n["a"] = a_val;
    n["b"] = b_val;
    n["c"] = c_val;

    EXPECT_EQ(n["a"].as_uint32(), a_val);
    EXPECT_EQ(n["b"].as_uint32(), b_val);
    EXPECT_EQ(n["c"].as_uint32(), c_val);
    

    io::save(n, "test_conduit_relay_io_dump.json");

    Node n_load;
    io::load("test_conduit_relay_io_dump.json",n_load);
    
    // note type diff for pure json
    EXPECT_EQ(n_load["a"].as_int64(), a_val);
    EXPECT_EQ(n_load["b"].as_int64(), b_val);
    EXPECT_EQ(n_load["c"].as_int64(), c_val);
    
    EXPECT_EQ(n_load["a"].to_uint32(), a_val);
    EXPECT_EQ(n_load["b"].to_uint32(), b_val);
    EXPECT_EQ(n_load["c"].to_uint32(), c_val);

    
    io::save(n, "test_conduit_relay_io_dump.conduit_json");

    n_load.reset();
    io::load("test_conduit_relay_io_dump.conduit_json",n_load);
    
    EXPECT_EQ(n_load["a"].as_uint32(), a_val);
    EXPECT_EQ(n_load["b"].as_uint32(), b_val);
    EXPECT_EQ(n_load["c"].as_uint32(), c_val);

    io::save(n, "test_conduit_relay_io_dump.conduit_base64_json");

    n_load.reset();
    io::load("test_conduit_relay_io_dump.conduit_base64_json",n_load);
    
    EXPECT_EQ(n_load["a"].as_uint32(), a_val);
    EXPECT_EQ(n_load["b"].as_uint32(), b_val);
    EXPECT_EQ(n_load["c"].as_uint32(), c_val);
}

// needed for Windows
namespace {
template<typename CharType>
constexpr const char * wrc(const CharType *char_ptr) {
  return reinterpret_cast<const char *>(char_ptr);
}
}

TEST(conduit_relay_io_basic, text_format_roundtrip_test)
{
    static const ::std::map<::std::string,::std::string> suffixes {
        {"json", "json"}, {"conduit_json", "json"}, {"conduit_base64_json", "json"},
        {"yaml", "yaml"}, {"conduit_base64_yaml", "yaml"}
    };
    static const struct Test_Case { ::std::string child_name; ::std::string value; } test_cases[] {
        {"object_name: ", "object_value: "},
        {"pI76<8\\gCkl2bA8OjS&/a[m0j!&U28@US$_0+.r4",  "\\\\//"},
        {"\001\b\f\n\t\r'\007", "\001\002\b\f\n\t\r'\007"}, // mostly control characters (unprintable ASCII)
        {wrc(u8"Cyrillic (Привет)"), wrc(u8"Latin accented (é)")},    // UTF-8 using 2-byte sequences
        {wrc(u8"CJK (日本語)"), wrc(u8"Euro sign (€)")},              // UTF-8 using 3-byte sequences
        {wrc(u8"Emoji (🚀)"), wrc(u8"Emoji (🚀)") }                   // UTF-8 using 4-byte sequences
    };
    for (const auto &test_case : test_cases) {
        for (const auto &pair: suffixes) {
            const ::std::string &protocol(pair.first);
            const ::std::string filename("conduit_" + pair.second + "_test." + pair.second);
            Node foo;
            Node &child(foo.add_child(test_case.child_name));
            child = test_case.value; // two backslashes followed by two forward slashes
            relay::io::save(foo, filename, protocol);
            Node read;
            EXPECT_NO_THROW(relay::io::load(filename, protocol, read)) << " protocol: " << protocol;
            EXPECT_EQ(read.number_of_children(), 1) << " protocol: " << protocol;
            if (read.number_of_children() >= 1) {
                EXPECT_EQ(read.child_names().front(), test_case.child_name) << " protocol: " << protocol;
            }
            EXPECT_TRUE(read.has_child(test_case.child_name));
            if (read.has_child(test_case.child_name)) {
                Node &read_child(read.child(test_case.child_name));
                EXPECT_EQ(read_child.as_string(), test_case.value) << " protocol: " << protocol;
            }
        }
    }
}


//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, yaml)
{
    uint32 a_val = 20;
    uint32 b_val = 8;
    uint32 c_val = 13;

    Node n;
    n["a"] = a_val;
    n["b"] = b_val;
    n["c"] = c_val;

    EXPECT_EQ(n["a"].as_uint32(), a_val);
    EXPECT_EQ(n["b"].as_uint32(), b_val);
    EXPECT_EQ(n["c"].as_uint32(), c_val);
    

    io::save(n, "test_conduit_relay_io_dump.yaml");

    Node n_load;
    io::load("test_conduit_relay_io_dump.yaml",n_load);
    
    // note type diff for pure json
    EXPECT_EQ(n_load["a"].as_int64(), a_val);
    EXPECT_EQ(n_load["b"].as_int64(), b_val);
    EXPECT_EQ(n_load["c"].as_int64(), c_val);
    
    EXPECT_EQ(n_load["a"].to_uint32(), a_val);
    EXPECT_EQ(n_load["b"].to_uint32(), b_val);
    EXPECT_EQ(n_load["c"].to_uint32(), c_val);

}



//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, identify_protocol)
{
    std::string protocol;

    // conduit bin check
    io::identify_protocol("test.conduit_bin",protocol);
    EXPECT_EQ(protocol,"conduit_bin");

    // json checks
    io::identify_protocol("test.conduit_json",protocol);
    EXPECT_EQ(protocol,"conduit_json");

    io::identify_protocol("test.conduit_base64_json",protocol);
    EXPECT_EQ(protocol,"conduit_base64_json");

    io::identify_protocol("test.json",protocol);
    EXPECT_EQ(protocol,"json");

    // yaml check
    io::identify_protocol("test.yaml",protocol);
    EXPECT_EQ(protocol,"yaml");

    // silo check
    io::identify_protocol("test.silo",protocol);
    EXPECT_EQ(protocol,"conduit_silo");

    // hdf5 checks
    io::identify_protocol("test.hdf5",protocol);
    EXPECT_EQ(protocol,"hdf5");

    io::identify_protocol("test.h5",protocol);
    EXPECT_EQ(protocol,"hdf5");

    // adios checks
    io::identify_protocol("test.bp",protocol);
    EXPECT_EQ(protocol,"adios");

    io::identify_protocol("test.bp",protocol);
    EXPECT_EQ(protocol,"adios");

    io::identify_protocol("test.adios",protocol);
    EXPECT_EQ(protocol,"adios");
}


//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, identify_file_type)
{
    std::string protocol;

    remove_path_if_exists("tout_ident_identify.empty");

    // create an empty file!
    std::ofstream ofs;
    ofs.open("tout_ident_identify.empty");
    ofs.close();

    remove_path_if_exists("tout_ident_identify.txt");

    // create a text file
    ofs.open("tout_ident_identify.txt");
    ofs << "stuff!" << std::endl;
    ofs.close();

    io::identify_file_type("tout_ident_ftype.empty",protocol);
    EXPECT_EQ(protocol,"unknown");

    io::identify_file_type("tout_ident_ftype.txt",protocol);
    EXPECT_EQ(protocol,"unknown");

    remove_path_if_exists("tout_ident_identify.json");
    remove_path_if_exists("tout_ident_identify.yaml");

    Node n;
    n["answer/is"] = 42;

    // create json and yaml files
    n.save("tout_identify_ftype.json");
    n.save("tout_identify_ftype.yaml");

    io::identify_file_type("tout_identify_ftype.json",protocol);
    EXPECT_EQ(protocol,"json");

    io::identify_file_type("tout_identify_ftype.yaml",protocol);
    EXPECT_EQ(protocol,"yaml");

    Node io_protos;
    relay::io::about(io_protos["io"]);
    bool hdf5_enabled = io_protos["io/protocols/hdf5"].as_string() == "enabled";
    if(hdf5_enabled)
    {
        remove_path_if_exists("tout_ident_identify.hdf5");

        // create a hdf5 file
        io::save(n,"tout_identify_ftype.hdf5");
        io::identify_file_type("tout_identify_ftype.hdf5",protocol);
        EXPECT_EQ(protocol,"hdf5");
    }
}


//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, save_load_subpath)
{
    std::vector<std::string> protos = { "conduit_bin",
                                        "json",
                                        "conduit_json",
                                        "conduit_base64_json",
                                        "yaml"};
    for(size_t i=0;i<protos.size();i++)
    {
        Node n, n_load;
        n["my/data/is/here"] = 42;
        n.print();
        io::save(n, "test_conduit_relay_io_save_load_subpath." + protos[i]);
        io::load("test_conduit_relay_io_save_load_subpath." + protos[i] + ":my/data/is/here",n_load);
        EXPECT_EQ(n["my/data/is/here"].to_int64(),n_load.to_int64());

        n = 2;
        n.print();
        // now save with subpath
        io::save(n,"test_conduit_relay_io_save_load_subpath." + protos[i] + ":my/data/is/here");
        io::load("test_conduit_relay_io_save_load_subpath." + protos[i],n_load);
        EXPECT_EQ(n.to_int64(),n_load["my/data/is/here"].to_int64());
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, save_merged_load_merged_subpath)
{
    std::vector<std::string> protos = { "conduit_bin",
                                        "json",
                                        "conduit_json",
                                        "conduit_base64_json",
                                        "yaml"};
    for(size_t i=0;i<protos.size();i++)
    {
        std::string obase = "test_conduit_relay_io_save_merged_load_merged_subpath.";
        Node n, n_load;
        n["my/data/is/here"] = 42;
        n.print();
        io::save(n, obase + protos[i]);
        n_load["my/data/is/there"] = 62;
        io::load_merged(obase + protos[i] + ":my/data/is", n_load["my/data/is"]);
        n_load.print();
        EXPECT_EQ(n_load["my/data/is/here"].to_int64(),42);
        EXPECT_EQ(n_load["my/data/is/there"].to_int64(),62);

        n.reset();
        n["where"] = 2;
        // now save with subpath
        io::save_merged(n,obase + protos[i] + ":my/data/is");
        io::load(obase + protos[i],n_load);
        n_load.print();
        EXPECT_EQ(n_load["my/data/is/where"].to_int64(),2);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_relay_io_basic, save_empty)
{
    Node n;
    io::save(n, "test_conduit_relay_io_save_empty.conduit_bin");
}
