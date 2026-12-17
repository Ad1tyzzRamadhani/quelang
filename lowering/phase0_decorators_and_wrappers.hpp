#pragma once
#include <string>
#include <unordered_map>
#include <vector>

class DecoratorAndWrapperPhase {
public:
    void run(FileProgram* program);

private:
    struct WrapperInfo {
        std::string name;
        std::string owner_struct; // kosong jika fungsi top-level
        Function* fn_node = nullptr;
        std::vector<Function::Param> wrap_params;
    };

    std::unordered_map<std::string, WrapperInfo> global_wrappers_;
    std::unordered_map<std::string, std::unordered_map<std::string, WrapperInfo>> struct_wrappers_;

    void collectWrappers(FileProgram* program);
    void transformFunction(
        Function* target,
        const std::string& owner_struct,
        std::vector<std::unique_ptr<Node>>& out_decls,
        std::vector<std::unique_ptr<Node>>& out_struct_members);
};
