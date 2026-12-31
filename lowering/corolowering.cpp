#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Pastikan `ast.hpp` di-#include sebelum file ini (misal di main.cpp atau via -include ast.hpp)
// #include "../ast.hpp"

namespace coro_lower {

struct YieldSite {
    int state_id = 0;
    Stmt* yield_stmt = nullptr;
};

struct ParamSlot {
    std::string name;
    const Type* type = nullptr; // tidak meng-copy Type*
};

struct LocalSlot {
    std::string name;
    const Type* type = nullptr;
    bool is_array = false;
};

struct CoroInfo {
    int uid = 0;
    std::string orig_name;          // misal: worker atau Struct_method
    std::string base_frame_name;    // "frame"
    std::string local_frame_name;   // misal: __frame_worker_1
    std::string resume_fn_name;     // misal: __frame_resume_worker_1
    std::string destroy_fn_name;    // misal: __frame_destroy_worker_1
    bool is_method = false;
    std::string owner_struct;
    std::string method_name;
    std::vector<ParamSlot> params;
    std::vector<LocalSlot> locals;
    std::vector<YieldSite> yields;
    const Type* ret_type = nullptr;
};

class CoroLowerer {
public:
    void run(FileProgram* program) {
        if (!program) return;

        ensure_base_frame_struct(program->decls);

        std::vector<std::unique_ptr<Node>> next_decls;
        next_decls.reserve(program->decls.size() * 3 + 4);

        for (auto& decl : program->decls) {
            if (auto* fn = dynamic_cast<Function*>(decl.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn, false, "");
                    std::string key = make_lookup_key(info);
                    coros_[key] = info;
                    frame_to_coro_[info.local_frame_name] = key;

                    // Global: struct __frame_<name>_<id> : frame, resume fn, destroy fn
                    generate_local_frame_struct_to(next_decls, coros_[key]);
                    generate_resume_and_destroy_to(next_decls, coros_[key], fn);

                    // Fungsi utama tetap bernama <name>(...) sebagai konstruktor frame
                    next_decls.push_back(lower_init_function(fn, coros_[key], false));
                    continue;
                }
            } else if (auto* sdef = dynamic_cast<StructDef*>(decl.get())) {
                lower_struct_coroutine_methods(sdef, next_decls);
            } else if (auto* ns = dynamic_cast<NamespaceDecl*>(decl.get())) {
                run_in_items(ns->items);
            }
            next_decls.push_back(std::move(decl));
        }

        program->decls = std::move(next_decls);

        for (auto& decl : program->decls) {
            rewrite_node(decl.get());
        }
    }

private:
    int next_coro_id_ = 1;
    std::unordered_map<std::string, CoroInfo> coros_;
    std::unordered_map<std::string, std::string> frame_to_coro_;
    std::unordered_map<std::string, std::string> var_to_frame_type_;

    static std::string make_lookup_key(const CoroInfo& info) {
        if (info.is_method && !info.owner_struct.empty()) {
            return info.owner_struct + "::" + info.method_name;
        }
        return info.orig_name;
    }

    void ensure_base_frame_struct(std::vector<std::unique_ptr<Node>>& decls) {
        for (const auto& d : decls) {
            if (auto* sd = dynamic_cast<StructDef*>(d.get())) {
                if (sd->name && !sd->name->parts.empty() && sd->name->parts.back() == "frame") {
                    return;
                }
            }
        }

        auto base_frame = std::make_unique<StructDef>();
        base_frame->name = std::make_unique<QualifiedName>();
        base_frame->name->parts = {"frame"};

        // int state;
        auto state_decl = std::make_unique<VarDecl>();
        state_decl->type = make_int_type();
        VarDecl::Item st_item;
        st_item.name = "state";
        state_decl->items.push_back(std::move(st_item));
        base_frame->members.push_back(std::move(state_decl));

        // bool (*resume)(frame*);
        std::vector<std::unique_ptr<Type>> resume_params;
        resume_params.push_back(make_ptr_type("frame"));
        auto resume_decl = std::make_unique<VarDecl>();
        resume_decl->type = make_func_ptr_type(make_bool_type(), std::move(resume_params));
        VarDecl::Item r_item;
        r_item.name = "resume";
        resume_decl->items.push_back(std::move(r_item));
        base_frame->members.push_back(std::move(resume_decl));

        // void (*destroy)(frame*);
        std::vector<std::unique_ptr<Type>> destroy_params;
        destroy_params.push_back(make_ptr_type("frame"));
        auto destroy_decl = std::make_unique<VarDecl>();
        destroy_decl->type = make_func_ptr_type(make_void_type(), std::move(destroy_params));
        VarDecl::Item d_item;
        d_item.name = "destroy";
        destroy_decl->items.push_back(std::move(d_item));
        base_frame->members.push_back(std::move(destroy_decl));

        decls.insert(decls.begin(), std::move(base_frame));
    }

    void lower_struct_coroutine_methods(StructDef* sdef, std::vector<std::unique_ptr<Node>>& global_out_decls) {
        if (!sdef) return;
        std::string sname = sdef->name ? qname_to_flat(sdef->name.get()) : "AnonStruct";

        std::vector<std::unique_ptr<Node>> kept_members;
        kept_members.reserve(sdef->members.size());

        for (auto& mem : sdef->members) {
            if (auto* mfn = dynamic_cast<Function*>(mem.get())) {
                if (mfn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(mfn, true, sname);
                    std::string key = make_lookup_key(info);
                    coros_[key] = info;
                    frame_to_coro_[info.local_frame_name] = key;

                    // Resume dan destroy tetap global
                    generate_local_frame_struct_to(global_out_decls, coros_[key]);
                    generate_resume_and_destroy_to(global_out_decls, coros_[key], mfn);

                    // Konstruktor init tetap berada di dalam method struct
                    kept_members.push_back(lower_init_function(mfn, coros_[key], true));
                    continue;
                }
            }
            kept_members.push_back(std::move(mem));
        }

        sdef->members = std::move(kept_members);
    }

    void run_in_items(std::vector<std::unique_ptr<Node>>& items) {
        ensure_base_frame_struct(items);

        std::vector<std::unique_ptr<Node>> next_items;
        next_items.reserve(items.size() * 3);

        for (auto& item : items) {
            if (auto* fn = dynamic_cast<Function*>(item.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn, false, "");
                    std::string key = make_lookup_key(info);
                    coros_[key] = info;
                    frame_to_coro_[info.local_frame_name] = key;

                    generate_local_frame_struct_to(next_items, coros_[key]);
                    generate_resume_and_destroy_to(next_items, coros_[key], fn);
                    next_items.push_back(lower_init_function(fn, coros_[key], false));
                    continue;
                }
            } else if (auto* sdef = dynamic_cast<StructDef*>(item.get())) {
                lower_struct_coroutine_methods(sdef, next_items);
            }
            next_items.push_back(std::move(item));
        }

        items = std::move(next_items);
        for (auto& item : items) {
            rewrite_node(item.get());
        }
    }

    static std::string qname_to_flat(const QualifiedName* qn) {
        if (!qn || qn->parts.empty()) return "anon_coro";
        std::string out;
        for (size_t i = 0; i < qn->parts.size(); ++i) {
            if (i > 0) out += "_";
            out += qn->parts[i];
        }
        return out;
    }

    static std::unique_ptr<Type> make_void_type() {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"void"};
        return t;
    }

    static std::unique_ptr<Type> make_int_type() {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"int"};
        return t;
    }

    static std::unique_ptr<Type> make_bool_type() {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"bool"};
        return t;
    }

    static std::unique_ptr<Type> make_ptr_type(const std::string& base_name) {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {base_name};
        TypeModifier mod;
        mod.kind = TypeModifier::Kind::Pointer;
        t->modifiers.push_back(std::move(mod));
        return t;
    }

    static std::unique_ptr<Type> make_func_ptr_type(
        std::unique_ptr<Type> ret_t,
        std::vector<std::unique_ptr<Type>> param_types
    ) {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"void"};

        TypeModifier fn_mod;
        fn_mod.kind = TypeModifier::Kind::FuncPtr;
        fn_mod.func_return = std::move(ret_t);
        for (auto& pt : param_types) {
            fn_mod.func_params.push_back(std::move(pt));
        }
        t->modifiers.push_back(std::move(fn_mod));
        return t;
    }

    static std::unique_ptr<Expr> make_ident_expr(const std::string& name) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Ident;
        e->ident = std::make_unique<QualifiedName>();
        e->ident->parts = {name};
        return e;
    }

    static std::unique_ptr<Expr> make_int_lit(int v) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Literal;
        e->literal = std::make_unique<Literal>();
        e->literal->kind = Literal::Kind::Number;
        e->literal->value = std::to_string(v);
        return e;
    }

    static std::unique_ptr<Expr> make_bool_lit(bool b) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Literal;
        e->literal = std::make_unique<Literal>();
        e->literal->kind = b ? Literal::Kind::True : Literal::Kind::False;
        e->literal->value = b ? "true" : "false";
        return e;
    }

    static std::unique_ptr<Expr> make_arrow_field(const std::string& obj_name, const std::string& field_name) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Postfix;
        e->postfix.base = make_ident_expr(obj_name);

        Expr::PostfixOp op;
        op.kind = Expr::PostfixOp::Kind::Arrow;
        op.name = field_name;
        e->postfix.ops.push_back(std::move(op));
        return e;
    }

    static std::unique_ptr<Expr> make_call_expr(const std::string& callee, std::vector<std::unique_ptr<Expr>> args) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Postfix;
        e->postfix.base = make_ident_expr(callee);

        Expr::PostfixOp call_op;
        call_op.kind = Expr::PostfixOp::Kind::Call;
        for (auto& a : args) {
            call_op.args.push_back(std::move(a));
        }
        e->postfix.ops.push_back(std::move(call_op));
        return e;
    }

    static std::unique_ptr<Expr> make_addr_of_expr(std::unique_ptr<Expr> target) {
        auto u = std::make_unique<Expr>();
        u->kind = Expr::Kind::Unary;
        u->unary.op = UnaryOp::Ref;
        u->unary.expr = std::move(target);
        return u;
    }

    static std::unique_ptr<Stmt> make_field_assign_stmt(
        const std::string& obj_name,
        const std::string& field_name,
        std::unique_ptr<Expr> rhs
    ) {
        auto assign = std::make_unique<Expr>();
        assign->kind = Expr::Kind::Assign;
        assign->assign.op = AssignOp::Assign;
        assign->assign.lhs = make_arrow_field(obj_name, field_name);
        assign->assign.rhs = std::move(rhs);

        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::ExprStmt;
        st->expr_stmt = std::move(assign);
        return st;
    }

    static std::unique_ptr<Stmt> make_expr_stmt(std::unique_ptr<Expr> ex) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::ExprStmt;
        st->expr_stmt = std::move(ex);
        return st;
    }

    static std::unique_ptr<Stmt> make_return_stmt(std::unique_ptr<Expr> val) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Return;
        st->return_values = std::move(val);
        return st;
    }

    static std::unique_ptr<Stmt> make_label_stmt(const std::string& lbl) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Label;
        st->label = lbl;
        return st;
    }

    static std::unique_ptr<Stmt> make_jump_stmt(const std::string& target) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Jump;
        st->jump_target = target;
        return st;
    }

    static std::unique_ptr<Stmt> make_var_decl_stmt(const std::string& name, std::unique_ptr<Type> t) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::VarDecl;
        st->var_decl.type = t ? std::move(t) : make_int_type();
        VarDecl::Item item;
        item.name = name;
        st->var_decl.items.push_back(std::move(item));
        return st;
    }

    static std::unique_ptr<Literal> clone_literal(const Literal* lit) {
        if (!lit) return nullptr;
        auto out = std::make_unique<Literal>();
        out->kind = lit->kind;
        out->value = lit->value;
        out->line_start = lit->line_start;
        out->column_start = lit->column_start;
        out->line_end = lit->line_end;
        out->column_end = lit->column_end;
        out->file = lit->file;
        return out;
    }

    static TypeModifier clone_modifier(const TypeModifier& mod) {
        TypeModifier out;
        out.kind = mod.kind;
        for (const auto& fp : mod.func_params) {
            out.func_params.push_back(clone_type(fp.get()));
        }
        if (mod.func_return) {
            out.func_return = clone_type(mod.func_return.get());
        }
        if (mod.throws_type) {
            out.throws_type = clone_type(mod.throws_type.get());
        }
        return out;
    }

    static std::unique_ptr<Type> clone_type(const Type* t) {
        if (!t) return nullptr;
        auto out = std::make_unique<Type>();
        out->is_array = t->is_array;
        out->unsized_array = t->unsized_array;
        out->qualifiers = t->qualifiers;
        out->line_start = t->line_start;
        out->column_start = t->column_start;
        out->line_end = t->line_end;
        out->column_end = t->column_end;
        out->file = t->file;

        if (t->base) {
            out->base = std::make_unique<QualifiedName>();
            out->base->parts = t->base->parts;
            out->base->is_absolute = t->base->is_absolute;
        }
        for (const auto& m : t->modifiers) {
            out->modifiers.push_back(clone_modifier(m));
        }
        if (t->bit_width) {
            out->bit_width = clone_literal(t->bit_width.get());
        }
        for (const auto& dim : t->array_dims) {
            out->array_dims.push_back(clone_literal(dim.get()));
        }
        return out;
    }

    static std::unique_ptr<Expr> clone_expr(const Expr* e, const std::unordered_set<std::string>& frame_vars) {
        if (!e) return nullptr;

        if (e->kind == Expr::Kind::Ident && e->ident && !e->ident->is_absolute && !e->ident->parts.empty()) {
            const std::string& name = e->ident->parts.back();
            if (name != "__coro" && frame_vars.count(name)) {
                return make_arrow_field("__coro", name);
            }
        }

        auto out = std::make_unique<Expr>();
        out->kind = e->kind;
        out->line_start = e->line_start;
        out->column_start = e->column_start;
        out->line_end = e->line_end;
        out->column_end = e->column_end;
        out->file = e->file;

        switch (e->kind) {
            case Expr::Kind::Literal:
                out->literal = clone_literal(e->literal.get());
                break;
            case Expr::Kind::Ident:
                if (e->ident) {
                    out->ident = std::make_unique<QualifiedName>();
                    out->ident->parts = e->ident->parts;
                    out->ident->is_absolute = e->ident->is_absolute;
                }
                break;
            case Expr::Kind::Group:
                out->group.expr = clone_expr(e->group.expr.get(), frame_vars);
                break;
            case Expr::Kind::Unary:
                out->unary.op = e->unary.op;
                out->unary.expr = clone_expr(e->unary.expr.get(), frame_vars);
                break;
            case Expr::Kind::Resume:
                out->resume_expr.expr = clone_expr(e->resume_expr.expr.get(), frame_vars);
                break;
            case Expr::Kind::Binary:
                out->binary.op = e->binary.op;
                out->binary.lhs = clone_expr(e->binary.lhs.get(), frame_vars);
                out->binary.rhs = clone_expr(e->binary.rhs.get(), frame_vars);
                break;
            case Expr::Kind::Assign:
                out->assign.op = e->assign.op;
                out->assign.lhs = clone_expr(e->assign.lhs.get(), frame_vars);
                out->assign.rhs = clone_expr(e->assign.rhs.get(), frame_vars);
                break;
            case Expr::Kind::Ternary:
                out->ternary.cond = clone_expr(e->ternary.cond.get(), frame_vars);
                out->ternary.then_expr = clone_expr(e->ternary.then_expr.get(), frame_vars);
                out->ternary.else_expr = clone_expr(e->ternary.else_expr.get(), frame_vars);
                break;
            case Expr::Kind::Cast:
                out->cast.base = clone_expr(e->cast.base.get(), frame_vars);
                out->cast.target = clone_type(e->cast.target.get());
                break;
            case Expr::Kind::Postfix:
                out->postfix.base = clone_expr(e->postfix.base.get(), frame_vars);
                for (const auto& op : e->postfix.ops) {
                    Expr::PostfixOp cop;
                    cop.kind = op.kind;
                    cop.name = op.name;
                    cop.index = clone_expr(op.index.get(), frame_vars);
                    for (const auto& a : op.args) {
                        cop.args.push_back(clone_expr(a.get(), frame_vars));
                    }
                    out->postfix.ops.push_back(std::move(cop));
                }
                break;
            case Expr::Kind::Intrinsic:
                out->intrinsic.name = e->intrinsic.name;
                out->intrinsic.type = clone_type(e->intrinsic.type.get());
                for (const auto& a : e->intrinsic.args) {
                    out->intrinsic.args.push_back(clone_expr(a.get(), frame_vars));
                }
                break;
            default:
                break;
        }
        return out;
    }

    static std::unique_ptr<Stmt> make_finish_and_destroy_block(const CoroInfo& info) {
        auto blk = std::make_unique<Stmt>();
        blk->kind = Stmt::Kind::Block;
        blk->block.stmts.push_back(make_field_assign_stmt("__coro", "state", make_int_lit(-1)));

        std::vector<std::unique_ptr<Expr>> args;
        args.push_back(make_ident_expr("__coro"));
        blk->block.stmts.push_back(make_expr_stmt(make_call_expr(info.destroy_fn_name, std::move(args))));
        blk->block.stmts.push_back(make_return_stmt(make_bool_lit(false)));
        return blk;
    }

    std::unique_ptr<Stmt> clone_and_lower_stmt(
        const Stmt* st,
        const CoroInfo& info,
        const std::unordered_set<std::string>& frame_vars,
        int& next_yield_id
    ) {
        if (!st) return nullptr;

        if (st->kind == Stmt::Kind::Yield) {
            int sid = next_yield_id++;
            std::string after_label = "__coro_resume_after_" + std::to_string(sid);

            auto blk = std::make_unique<Stmt>();
            blk->kind = Stmt::Kind::Block;
            blk->block.stmts.push_back(make_field_assign_stmt("__coro", "state", make_int_lit(sid)));
            blk->block.stmts.push_back(make_return_stmt(make_bool_lit(true)));
            blk->block.stmts.push_back(make_label_stmt(after_label));
            return blk;
        }

        // Early return di dalam coroutine: selesaikan state, panggil destroy, lalu return false
        if (st->kind == Stmt::Kind::Return) {
            return make_finish_and_destroy_block(info);
        }

        // ForIn: for (T i in iter) -> T i; for (i in iter)
        if (st->kind == Stmt::Kind::ForIn) {
            auto wrapper = std::make_unique<Stmt>();
            wrapper->kind = Stmt::Kind::Block;

            if (st->for_in_stmt.var_type && !st->for_in_stmt.var_name.empty()) {
                if (!frame_vars.count(st->for_in_stmt.var_name)) {
                    wrapper->block.stmts.push_back(
                        make_var_decl_stmt(st->for_in_stmt.var_name, clone_type(st->for_in_stmt.var_type.get()))
                    );
                }
            }

            auto lowered_for = std::make_unique<Stmt>();
            lowered_for->kind = Stmt::Kind::ForIn;
            lowered_for->line_start = st->line_start;
            lowered_for->column_start = st->column_start;
            lowered_for->line_end = st->line_end;
            lowered_for->column_end = st->column_end;
            lowered_for->file = st->file;
            lowered_for->for_in_stmt.var_name = st->for_in_stmt.var_name;
            lowered_for->for_in_stmt.var_type = nullptr; // tipe dipindahkan ke deklarasi di atas
            lowered_for->for_in_stmt.iterable = clone_expr(st->for_in_stmt.iterable.get(), frame_vars);
            lowered_for->for_in_stmt.where_cond = clone_expr(st->for_in_stmt.where_cond.get(), frame_vars);
            lowered_for->for_in_stmt.body = clone_and_lower_stmt(st->for_in_stmt.body.get(), info, frame_vars, next_yield_id);

            wrapper->block.stmts.push_back(std::move(lowered_for));
            return wrapper;
        }

        auto out = std::make_unique<Stmt>();
        out->kind = st->kind;
        out->label = st->label;
        out->jump_target = st->jump_target;
        out->line_start = st->line_start;
        out->column_start = st->column_start;
        out->line_end = st->line_end;
        out->column_end = st->column_end;
        out->file = st->file;

        switch (st->kind) {
            case Stmt::Kind::Block: {
                for (const auto& child : st->block.stmts) {
                    if (child) {
                        out->block.stmts.push_back(clone_and_lower_stmt(child.get(), info, frame_vars, next_yield_id));
                    }
                }
                break;
            }
            case Stmt::Kind::VarDecl: {
                auto lowered_blk = std::make_unique<Stmt>();
                lowered_blk->kind = Stmt::Kind::Block;

                for (const auto& item : st->var_decl.items) {
                    if (frame_vars.count(item.name)) {
                        if (item.init) {
                            lowered_blk->block.stmts.push_back(
                                make_field_assign_stmt("__coro", item.name, clone_expr(item.init.get(), frame_vars))
                            );
                        }
                        continue;
                    }

                    auto single_decl = std::make_unique<Stmt>();
                    single_decl->kind = Stmt::Kind::VarDecl;
                    single_decl->var_decl.visibility = st->var_decl.visibility;
                    single_decl->var_decl.type = clone_type(st->var_decl.type.get());
                    single_decl->var_decl.is_atomic = st->var_decl.is_atomic;
                    single_decl->var_decl.is_static = st->var_decl.is_static;
                    single_decl->var_decl.is_extern = st->var_decl.is_extern;
                    single_decl->var_decl.is_none = st->var_decl.is_none;

                    VarDecl::Item citem;
                    citem.name = item.name;
                    citem.init = clone_expr(item.init.get(), frame_vars);
                    citem.bit_width = clone_literal(item.bit_width.get());
                    citem.is_array = item.is_array;
                    for (const auto& a : item.args) {
                        citem.args.push_back(clone_expr(a.get(), frame_vars));
                    }
                    single_decl->var_decl.items.push_back(std::move(citem));
                    lowered_blk->block.stmts.push_back(std::move(single_decl));
                }

                return lowered_blk;
            }
            case Stmt::Kind::ExprStmt: {
                out->expr_stmt = clone_expr(st->expr_stmt.get(), frame_vars);
                break;
            }
            case Stmt::Kind::If: {
                out->if_stmt.cond = clone_expr(st->if_stmt.cond.get(), frame_vars);
                out->if_stmt.then_block = clone_and_lower_stmt(st->if_stmt.then_block.get(), info, frame_vars, next_yield_id);
                for (const auto& el : st->if_stmt.elifs) {
                    Stmt::IfStmt::Elif cel;
                    cel.cond = clone_expr(el.cond.get(), frame_vars);
                    cel.block = clone_and_lower_stmt(el.block.get(), info, frame_vars, next_yield_id);
                    out->if_stmt.elifs.push_back(std::move(cel));
                }
                out->if_stmt.else_block = clone_and_lower_stmt(st->if_stmt.else_block.get(), info, frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::While: {
                out->while_stmt.cond = clone_expr(st->while_stmt.cond.get(), frame_vars);
                out->while_stmt.body = clone_and_lower_stmt(st->while_stmt.body.get(), info, frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::DoStmt: {
                out->do_stmt.body = clone_and_lower_stmt(st->do_stmt.body.get(), info, frame_vars, next_yield_id);
                out->do_stmt.cond = clone_expr(st->do_stmt.cond.get(), frame_vars);
                out->do_stmt.iscatch = st->do_stmt.iscatch;
                out->do_stmt.catch_body = clone_and_lower_stmt(st->do_stmt.catch_body.get(), info, frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::SwitchCase: {
                out->switch_stmt.expr = clone_expr(st->switch_stmt.expr.get(), frame_vars);
                for (const auto& c : st->switch_stmt.cases) {
                    Stmt::SwitchStmt::Case cc;
                    cc.is_default = c.is_default;
                    for (const auto& v : c.values) {
                        cc.values.push_back(clone_expr(v.get(), frame_vars));
                    }
                    cc.body = clone_and_lower_stmt(c.body.get(), info, frame_vars, next_yield_id);
                    out->switch_stmt.cases.push_back(std::move(cc));
                }
                break;
            }
            case Stmt::Kind::Unsafe: {
                out->unsafe_stmt.stmt = clone_and_lower_stmt(st->unsafe_stmt.stmt.get(), info, frame_vars, next_yield_id);
                break;
            }
            default:
                break;
        }
        return out;
    }

    CoroInfo analyze_coroutine(Function* fn, bool is_method, const std::string& owner_struct) {
        CoroInfo info;
        info.uid = next_coro_id_++;
        info.is_method = is_method;
        info.owner_struct = owner_struct;

        std::string raw_name = qname_to_flat(fn->name.get());
        if (is_method && !owner_struct.empty() && raw_name.find(owner_struct + "_") != 0) {
            info.method_name = raw_name;
            info.orig_name = owner_struct + "_" + raw_name;
        } else {
            info.method_name = raw_name;
            info.orig_name = raw_name;
        }

        std::string suffix = info.orig_name + "_" + std::to_string(info.uid);
        info.base_frame_name = "frame";
        info.local_frame_name = "__frame_" + suffix;
        info.resume_fn_name = "__frame_resume_" + suffix;
        info.destroy_fn_name = "__frame_destroy_" + suffix;
        info.ret_type = fn->return_types.get();

        for (const auto& p : fn->params) {
            info.params.push_back(ParamSlot{p.name, p.type.get()});
        }

        int next_state = 1; // 0 = awal, 1..N = yield, -1 = selesai
        collect_locals_and_yields(fn->body.get(), info, next_state);
        return info;
    }

    void collect_locals_and_yields(Stmt* stmt, CoroInfo& info, int& next_state) {
        if (!stmt) return;

        switch (stmt->kind) {
            case Stmt::Kind::VarDecl: {
                const Type* decl_t = stmt->var_decl.type.get();
                for (const auto& item : stmt->var_decl.items) {
                    info.locals.push_back(LocalSlot{item.name, decl_t, item.is_array});
                }
                break;
            }
            case Stmt::Kind::Yield: {
                info.yields.push_back(YieldSite{next_state++, stmt});
                break;
            }
            case Stmt::Kind::Block: {
                for (auto& s : stmt->block.stmts) {
                    collect_locals_and_yields(s.get(), info, next_state);
                }
                break;
            }
            case Stmt::Kind::If: {
                collect_locals_and_yields(stmt->if_stmt.then_block.get(), info, next_state);
                for (auto& el : stmt->if_stmt.elifs) {
                    collect_locals_and_yields(el.block.get(), info, next_state);
                }
                collect_locals_and_yields(stmt->if_stmt.else_block.get(), info, next_state);
                break;
            }
            case Stmt::Kind::While: {
                collect_locals_and_yields(stmt->while_stmt.body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::DoStmt: {
                collect_locals_and_yields(stmt->do_stmt.body.get(), info, next_state);
                collect_locals_and_yields(stmt->do_stmt.catch_body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::ForIn: {
                if (!stmt->for_in_stmt.var_name.empty()) {
                    info.locals.push_back(LocalSlot{
                        stmt->for_in_stmt.var_name,
                        stmt->for_in_stmt.var_type ? stmt->for_in_stmt.var_type.get() : make_int_type().release(),
                        false
                    });
                }
                collect_locals_and_yields(stmt->for_in_stmt.body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::SwitchCase: {
                for (auto& c : stmt->switch_stmt.cases) {
                    collect_locals_and_yields(c.body.get(), info, next_state);
                }
                break;
            }
            case Stmt::Kind::Unsafe: {
                collect_locals_and_yields(stmt->unsafe_stmt.stmt.get(), info, next_state);
                break;
            }
            default:
                break;
        }
    }

    void generate_local_frame_struct_to(std::vector<std::unique_ptr<Node>>& out_decls, const CoroInfo& info) {
        auto sdef = std::make_unique<StructDef>();
        sdef->name = std::make_unique<QualifiedName>();
        sdef->name->parts = {info.local_frame_name};

        // Sertakan field dasar frame (state, resume, destroy) secara eksplisit agar layout field konsisten
        auto state_decl = std::make_unique<VarDecl>();
        state_decl->type = make_int_type();
        VarDecl::Item st_item;
        st_item.name = "state";
        state_decl->items.push_back(std::move(st_item));
        sdef->members.push_back(std::move(state_decl));

        std::vector<std::unique_ptr<Type>> resume_params;
        resume_params.push_back(make_ptr_type("frame"));
        auto resume_decl = std::make_unique<VarDecl>();
        resume_decl->type = make_func_ptr_type(make_bool_type(), std::move(resume_params));
        VarDecl::Item r_item;
        r_item.name = "resume";
        resume_decl->items.push_back(std::move(r_item));
        sdef->members.push_back(std::move(resume_decl));

        std::vector<std::unique_ptr<Type>> destroy_params;
        destroy_params.push_back(make_ptr_type("frame"));
        auto destroy_decl = std::make_unique<VarDecl>();
        destroy_decl->type = make_func_ptr_type(make_void_type(), std::move(destroy_params));
        VarDecl::Item d_item;
        d_item.name = "destroy";
        destroy_decl->items.push_back(std::move(d_item));
        sdef->members.push_back(std::move(destroy_decl));

        for (const auto& p : info.params) {
            auto p_decl = std::make_unique<VarDecl>();
            p_decl->type = p.type ? clone_type(p.type) : make_int_type();
            VarDecl::Item p_item;
            p_item.name = p.name;
            p_decl->items.push_back(std::move(p_item));
            sdef->members.push_back(std::move(p_decl));
        }

        for (const auto& loc : info.locals) {
            auto l_decl = std::make_unique<VarDecl>();
            l_decl->type = loc.type ? clone_type(loc.type) : make_int_type();
            VarDecl::Item l_item;
            l_item.name = loc.name;
            l_item.is_array = loc.is_array;
            l_decl->items.push_back(std::move(l_item));
            sdef->members.push_back(std::move(l_decl));
        }

        out_decls.push_back(std::move(sdef));
    }

    // Fungsi utama bertindak sebagai konstruktor frame (menggunakan nama fungsi asli, tanpa *_init)
    std::unique_ptr<Function> lower_init_function(Function* orig_fn, const CoroInfo& info, bool as_method) {
        auto init_fn = std::make_unique<Function>();
        init_fn->visibility = orig_fn->visibility;
        init_fn->is_static = orig_fn->is_static;
        init_fn->is_const = orig_fn->is_const;
        init_fn->is_coroutine = false;
        init_fn->return_types = make_ptr_type(info.base_frame_name);

        if (orig_fn->name) {
            init_fn->name = std::make_unique<QualifiedName>();
            init_fn->name->parts = orig_fn->name->parts;
            init_fn->name->is_absolute = orig_fn->name->is_absolute;
        } else {
            init_fn->name = std::make_unique<QualifiedName>();
            init_fn->name->parts = {as_method ? info.method_name : info.orig_name};
        }

        for (const auto& p : info.params) {
            Function::Param cp;
            cp.name = p.name;
            cp.type = p.type ? clone_type(p.type) : make_int_type();
            init_fn->params.push_back(std::move(cp));
        }

        auto init_body = std::make_unique<Stmt>();
        init_body->kind = Stmt::Kind::Block;

        // __frame_<name>_<id>* __frame = __qalloc(256);
        std::vector<std::unique_ptr<Expr>> alloc_args;
        alloc_args.push_back(make_int_lit(256));

        auto frame_decl = std::make_unique<Stmt>();
        frame_decl->kind = Stmt::Kind::VarDecl;
        frame_decl->var_decl.type = make_ptr_type(info.local_frame_name);
        VarDecl::Item f_item;
        f_item.name = "__frame";
        f_item.init = make_call_expr("__qalloc", std::move(alloc_args));
        frame_decl->var_decl.items.push_back(std::move(f_item));
        init_body->block.stmts.push_back(std::move(frame_decl));

        // __frame->state = 0;
        init_body->block.stmts.push_back(make_field_assign_stmt("__frame", "state", make_int_lit(0)));
        // Masukkan alamat fungsi resume & destroy ke slot pointer di struct frame
        init_body->block.stmts.push_back(
            make_field_assign_stmt("__frame", "resume", make_addr_of_expr(make_ident_expr(info.resume_fn_name)))
        );
        init_body->block.stmts.push_back(
            make_field_assign_stmt("__frame", "destroy", make_addr_of_expr(make_ident_expr(info.destroy_fn_name)))
        );

        for (const auto& p : info.params) {
            init_body->block.stmts.push_back(make_field_assign_stmt("__frame", p.name, make_ident_expr(p.name)));
        }

        init_body->block.stmts.push_back(make_return_stmt(make_ident_expr("__frame")));
        init_fn->body = std::move(init_body);
        return init_fn;
    }

    void generate_resume_and_destroy_to(std::vector<std::unique_ptr<Node>>& out_decls, const CoroInfo& info, Function* orig_fn) {
        // 1. void __frame_destroy_<name>_<id>(__frame_<name>_<id>* __coro)
        auto destroy_fn = std::make_unique<Function>();
        destroy_fn->name = std::make_unique<QualifiedName>();
        destroy_fn->name->parts = {info.destroy_fn_name};
        destroy_fn->is_coroutine = false;
        destroy_fn->return_types = make_void_type();

        Function::Param d_param;
        d_param.name = "__coro";
        d_param.type = make_ptr_type(info.local_frame_name);
        destroy_fn->params.push_back(std::move(d_param));

        auto destroy_body = std::make_unique<Stmt>();
        destroy_body->kind = Stmt::Kind::Block;

        std::vector<std::unique_ptr<Expr>> free_args;
        free_args.push_back(make_ident_expr("__coro"));
        destroy_body->block.stmts.push_back(make_expr_stmt(make_call_expr("__qfree", std::move(free_args))));
        destroy_fn->body = std::move(destroy_body);
        out_decls.push_back(std::move(destroy_fn));

        // 2. bool __frame_resume_<name>_<id>(__frame_<name>_<id>* __coro)
        auto resume_fn = std::make_unique<Function>();
        resume_fn->name = std::make_unique<QualifiedName>();
        resume_fn->name->parts = {info.resume_fn_name};
        resume_fn->is_coroutine = false;
        resume_fn->return_types = make_bool_type();

        Function::Param self_param;
        self_param.name = "__coro";
        self_param.type = make_ptr_type(info.local_frame_name);
        resume_fn->params.push_back(std::move(self_param));

        auto resume_body = std::make_unique<Stmt>();
        resume_body->kind = Stmt::Kind::Block;

        std::unordered_set<std::string> frame_vars;
        for (const auto& p : info.params) frame_vars.insert(p.name);
        for (const auto& loc : info.locals) frame_vars.insert(loc.name);

        // Jika sudah selesai (state == -1), langsung return false
        auto done_cmp = std::make_unique<Expr>();
        done_cmp->kind = Expr::Kind::Binary;
        done_cmp->binary.op = BinaryOp::Eq;
        done_cmp->binary.lhs = make_arrow_field("__coro", "state");
        done_cmp->binary.rhs = make_int_lit(-1);

        auto done_blk = std::make_unique<Stmt>();
        done_blk->kind = Stmt::Kind::Block;
        done_blk->block.stmts.push_back(make_return_stmt(make_bool_lit(false)));

        auto if_done = std::make_unique<Stmt>();
        if_done->kind = Stmt::Kind::If;
        if_done->if_stmt.cond = std::move(done_cmp);
        if_done->if_stmt.then_block = std::move(done_blk);
        resume_body->block.stmts.push_back(std::move(if_done));

        // Dispatch state untuk tiap yield point
        for (const auto& ys : info.yields) {
            auto cmp = std::make_unique<Expr>();
            cmp->kind = Expr::Kind::Binary;
            cmp->binary.op = BinaryOp::Eq;
            cmp->binary.lhs = make_arrow_field("__coro", "state");
            cmp->binary.rhs = make_int_lit(ys.state_id);

            auto jump_blk = std::make_unique<Stmt>();
            jump_blk->kind = Stmt::Kind::Block;
            jump_blk->block.stmts.push_back(make_jump_stmt("__coro_resume_after_" + std::to_string(ys.state_id)));

            auto if_st = std::make_unique<Stmt>();
            if_st->kind = Stmt::Kind::If;
            if_st->if_stmt.cond = std::move(cmp);
            if_st->if_stmt.then_block = std::move(jump_blk);
            resume_body->block.stmts.push_back(std::move(if_st));
        }

        int next_yield_id = 1;
        if (orig_fn && orig_fn->body) {
            if (orig_fn->body->kind == Stmt::Kind::Block) {
                for (const auto& child : orig_fn->body->block.stmts) {
                    if (child) {
                        resume_body->block.stmts.push_back(
                            clone_and_lower_stmt(child.get(), info, frame_vars, next_yield_id)
                        );
                    }
                }
            } else {
                resume_body->block.stmts.push_back(
                    clone_and_lower_stmt(orig_fn->body.get(), info, frame_vars, next_yield_id)
                );
            }
        }

        // Selesai normal: state = -1, panggil destroy otomatis, return false
        resume_body->block.stmts.push_back(make_finish_and_destroy_block(info));

        resume_fn->body = std::move(resume_body);
        out_decls.push_back(std::move(resume_fn));
    }

    void rewrite_expr(Expr* expr) {
        if (!expr) return;

        if (expr->kind == Expr::Kind::Resume && expr->resume_expr.expr) {
            rewrite_expr(expr->resume_expr.expr.get());

            std::unordered_set<std::string> empty_vars;
            auto target_for_arrow = clone_expr(expr->resume_expr.expr.get(), empty_vars);
            auto target_for_arg = std::move(expr->resume_expr.expr);

            auto indirect_call = std::make_unique<Expr>();
            indirect_call->kind = Expr::Kind::Postfix;
            indirect_call->file = expr->file;
            indirect_call->line_start = expr->line_start;
            indirect_call->column_start = expr->column_start;
            indirect_call->postfix.base = std::move(target_for_arrow);

            Expr::PostfixOp arrow_resume;
            arrow_resume.kind = Expr::PostfixOp::Kind::Arrow;
            arrow_resume.name = "resume";
            indirect_call->postfix.ops.push_back(std::move(arrow_resume));

            Expr::PostfixOp call_op;
            call_op.kind = Expr::PostfixOp::Kind::Call;
            call_op.args.push_back(std::move(target_for_arg));
            indirect_call->postfix.ops.push_back(std::move(call_op));

            *expr = std::move(*indirect_call);
            return;
        }

        switch (expr->kind) {
            case Expr::Kind::Group:
                rewrite_expr(expr->group.expr.get());
                break;
            case Expr::Kind::Unary:
                rewrite_expr(expr->unary.expr.get());
                break;
            case Expr::Kind::Binary:
                rewrite_expr(expr->binary.lhs.get());
                rewrite_expr(expr->binary.rhs.get());
                break;
            case Expr::Kind::Assign:
                rewrite_expr(expr->assign.lhs.get());
                rewrite_expr(expr->assign.rhs.get());
                break;
            case Expr::Kind::Ternary:
                rewrite_expr(expr->ternary.cond.get());
                rewrite_expr(expr->ternary.then_expr.get());
                rewrite_expr(expr->ternary.else_expr.get());
                break;
            case Expr::Kind::Cast:
                rewrite_expr(expr->cast.base.get());
                break;
            case Expr::Kind::Postfix: {
                rewrite_expr(expr->postfix.base.get());
                for (auto& op : expr->postfix.ops) {
                    if (op.index) rewrite_expr(op.index.get());
                    for (auto& a : op.args) rewrite_expr(a.get());
                }
                break;
            }
            case Expr::Kind::Intrinsic:
                for (auto& a : expr->intrinsic.args) rewrite_expr(a.get());
                break;
            default:
                break;
        }
    }

    void rewrite_node(Node* node) {
        if (!node) return;

        if (auto* expr = dynamic_cast<Expr*>(node)) {
            rewrite_expr(expr);
            return;
        }

        if (auto* fn = dynamic_cast<Function*>(node)) {
            rewrite_node(fn->body.get());
            return;
        }

        if (auto* sdef = dynamic_cast<StructDef*>(node)) {
            for (auto& mem : sdef->members) {
                rewrite_node(mem.get());
            }
            return;
        }

        if (auto* st = dynamic_cast<Stmt*>(node)) {
            switch (st->kind) {
                case Stmt::Kind::Block:
                    for (auto& s : st->block.stmts) rewrite_node(s.get());
                    break;
                case Stmt::Kind::VarDecl: {
                    std::string decl_frame_type;
                    if (st->var_decl.type && st->var_decl.type->base && !st->var_decl.type->base->parts.empty()) {
                        const std::string& bname = st->var_decl.type->base->parts.back();
                        if (frame_to_coro_.count(bname) || bname == "frame") {
                            decl_frame_type = bname;
                        }
                    }

                    for (auto& item : st->var_decl.items) {
                        if (item.init) rewrite_expr(item.init.get());
                        for (auto& a : item.args) rewrite_expr(a.get());
                        if (!decl_frame_type.empty()) {
                            var_to_frame_type_[item.name] = decl_frame_type;
                        }
                    }
                    break;
                }
                case Stmt::Kind::If:
                    rewrite_expr(st->if_stmt.cond.get());
                    rewrite_node(st->if_stmt.then_block.get());
                    for (auto& el : st->if_stmt.elifs) {
                        rewrite_expr(el.cond.get());
                        rewrite_node(el.block.get());
                    }
                    rewrite_node(st->if_stmt.else_block.get());
                    break;
                case Stmt::Kind::While:
                    rewrite_expr(st->while_stmt.cond.get());
                    rewrite_node(st->while_stmt.body.get());
                    break;
                case Stmt::Kind::DoStmt:
                    rewrite_node(st->do_stmt.body.get());
                    rewrite_expr(st->do_stmt.cond.get());
                    rewrite_node(st->do_stmt.catch_body.get());
                    break;
                case Stmt::Kind::ForIn:
                    rewrite_expr(st->for_in_stmt.iterable.get());
                    rewrite_expr(st->for_in_stmt.where_cond.get());
                    rewrite_node(st->for_in_stmt.body.get());
                    break;
                case Stmt::Kind::SwitchCase:
                    rewrite_expr(st->switch_stmt.expr.get());
                    for (auto& c : st->switch_stmt.cases) {
                        for (auto& v : c.values) rewrite_expr(v.get());
                        rewrite_node(c.body.get());
                    }
                    break;
                case Stmt::Kind::Unsafe:
                    rewrite_node(st->unsafe_stmt.stmt.get());
                    break;
                case Stmt::Kind::ExprStmt:
                    rewrite_expr(st->expr_stmt.get());
                    break;
                case Stmt::Kind::Return:
                    rewrite_expr(st->return_values.get());
                    break;
                default:
                    break;
            }
        }
    }

    std::string infer_resume_callee(const Expr* target) const {
        if (target && target->kind == Expr::Kind::Ident && target->ident && !target->ident->parts.empty()) {
            const std::string& var_name = target->ident->parts.back();
            auto vit = var_to_frame_type_.find(var_name);
            if (vit != var_to_frame_type_.end()) {
                auto fit = frame_to_coro_.find(vit->second);
                if (fit != frame_to_coro_.end()) {
                    auto cit = coros_.find(fit->second);
                    if (cit != coros_.end()) {
                        return cit->second.resume_fn_name;
                    }
                }
            }
        }

        if (coros_.size() == 1) {
            return coros_.begin()->second.resume_fn_name;
        }
        return "__coro_resume";
    }
};

void run(FileProgram* program) {
    CoroLowerer lowerer;
    lowerer.run(program);
}

} // namespace coro_lower
