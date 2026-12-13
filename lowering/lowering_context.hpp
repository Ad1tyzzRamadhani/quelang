#pragma once

#include <memory>
#include <vector>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <stdexcept>

struct LoweringContext {
    Type* current_return_type = nullptr;
    std::string current_func_name_;
    std::unordered_set<std::string> throwing_functions;

    int err_var_counter = 0;
    int coalesce_counter = 0;
    int label_counter = 0;
    int temp_var_counter = 0;
    int iface_tmp_counter_ = 0;
    size_t stream_counter_ = 0;
    std::unordered_map<std::string, std::string> stream_target_idx_vars_;

    std::unordered_map<std::string, bool> struct_has_dtor_;
    std::unordered_map<std::string, bool> struct_has_ctor_;
    std::unordered_map<std::string, std::unordered_set<std::string>> struct_methods_;

    struct LocalVarInfo {
        std::string name;
        std::string structType;
    };
    std::vector<std::vector<LocalVarInfo>> scope_dtor_stack_;

    struct NamespaceContext {
        std::string prefix;
        std::unordered_set<std::string> symbols;
    };
    std::vector<NamespaceContext> ns_stack_;
    std::unordered_set<std::string> ns_vars_;
    std::unordered_map<std::string, std::unordered_set<std::string>> ns_all_symbols_;
    std::vector<std::unordered_set<std::string>> local_scopes_;

    struct FuncParamIfaceInfo {
        std::string ifaceName;
        bool isPtr = false;
    };
    std::unordered_map<std::string, std::vector<FuncParamIfaceInfo>> func_param_ifaces_;
    std::unordered_map<std::string, FuncParamIfaceInfo> func_return_iface_types_;

    struct StructFieldMeta {
        std::string name;
        std::string mangledType;
        bool isPtr = false;
        size_t arrayCount = 1;
    };
    std::unordered_map<std::string, std::vector<StructFieldMeta>> struct_fields_;

    struct FieldMeta {
        std::string typeName;
        bool isPtr = false;
        size_t arrayCount = 1;
    };
    std::unordered_map<std::string, std::vector<FieldMeta>> union_fields_;
    std::unordered_map<std::string, size_t> enum_sizes_;

    struct InterfaceMethodMeta {
        std::string name;
        std::string mangledReturnType;
        std::vector<std::string> paramTypes;
        bool is_const = false;
        bool is_throws = false;
    };

    struct InterfaceMeta {
        std::string name;
        std::vector<UnionDef::Field> fields;
        std::vector<InterfaceMethodMeta> methods;
    };
    std::unordered_map<std::string, InterfaceMeta> interfaces_;
    std::unordered_map<std::string, std::string> struct_parent_iface_;
    std::unordered_map<std::string, std::string> var_interface_types_;
    std::unordered_set<std::string> emitted_iface_support_;

    std::unordered_map<std::string, std::string> var_struct_types_;
    std::unordered_map<std::string, std::string> func_return_struct_types_;
    std::unordered_map<std::string, std::string> pointer_struct_vars_;
    std::unordered_map<std::string, Type*> funcptr_types_;

    void reset();

    std::string nextErrVarName();
    std::string nextCoalesceVarName();
    std::string nextTempObjName();
    std::string nextIfaceTmpName(const std::string& prefix = "__iface_tmp_");

    std::string currentNsPrefix() const;
    bool isNamespaceVar(const std::string& name) const;
    std::string qualifyNsName(const std::string& name) const;
    bool isShadowedByLocal(const std::string& name) const;

    size_t arrayElemCount(const Type* t) const;
    void collectUnionFields(UnionDef* un, const std::string& mangledName);
    void collectStructFields(StructDef* st, const std::string& mangledStructName);
    void collectStructTree(StructDef* st, const std::string& mangledStructName);

    std::unique_ptr<Expr> createDefaultReturnExpr(const Type* retType) const;
    size_t sizeofRaw(const std::string& name, bool isPtr, std::unordered_set<std::string>& seen) const;
    size_t sizeofType(const Type* t) const;
    std::unique_ptr<Stmt> lowerArrayStreamToWhile(const Stmt* streamStmt);

    std::string resolveKnownStructName(const std::string& candidate) const;
    std::string resolveUnqualifiedInNs(const std::string& name) const;
    std::string resolveQualifiedParts(const std::vector<std::string>& parts) const;

    bool isInterfaceTypeName(const std::string& typeName, std::string& outIface) const;
    FuncParamIfaceInfo classifyInterfaceType(const Type* t) const;
    void recordFunctionInterfaceMetadata(const std::string& fnName, Function* fn);
    std::string resolveInterfaceFromExpr(const Expr* expr, bool& outIsPointerToFatPtr) const;
    std::unique_ptr<Expr> buildFatPtrValueExpr(std::unique_ptr<Expr> targetExpr, bool isPointerToFatPtr) const;
    std::unique_ptr<Stmt> buildFatPtrTempAndAssignStmts(
        const std::string& tmpName,
        const std::string& ifaceName,
        const std::string& implStruct,
        std::unique_ptr<Expr> rawImplExpr
    ) const;

    TypeModifier cloneTypeModifier(const TypeModifier& src) const;
    std::unique_ptr<Type> cloneType(const Type* src) const;
    std::unique_ptr<Expr> cloneExpr(const Expr* src) const;

    bool isPointerLikeType(const Type* type) const;
    std::unique_ptr<Type> makePtrType() const;
    std::unique_ptr<Type> makeNamedValueType(const std::string& typeName) const;
    std::unique_ptr<Type> makeStructPointerType(const std::string& mangledStructName) const;
    std::unique_ptr<Type> makeStructValueType(const std::string& mangledStructName) const;

    std::unique_ptr<Expr> makeIdentExpr(const std::string& name, bool isAbs = false) const;
    std::unique_ptr<Expr> makeRefExpr(const std::string& name) const;
    std::unique_ptr<Expr> makeNullLiteral() const;

    void recordVarStructType(const std::string& varName, Type* type);
    std::string getFieldStructType(const std::string& structName, const std::string& fieldName) const;
    std::string inferExprStructType(const Expr* expr) const;
    bool isExprAlreadyPointer(const Expr* expr) const;
    std::unique_ptr<Expr> makeReceiverPointerExpr(const Expr* receiver) const;

    bool isConstructCallExpr(const Expr* expr, std::string& outStructName) const;
    void lowerConstructorCallInInit(const std::string& targetVarName, Expr* initExpr);
    std::unique_ptr<Stmt> makeDestructCallStmt(const std::string& varName, const std::string& structType) const;
};
