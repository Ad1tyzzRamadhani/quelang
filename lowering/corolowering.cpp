#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Asumsikan header AST kamu sudah di-#include sebelum file ini:
// #include "ast.hpp"

namespace coro_lower {

struct YieldSite {
    int state_id;
    Stmt* yield_stmt;
};

struct CoroInfo {
    std::string orig_name;
    std::string frame_type_name;   // T (misal: counter__CoroFrame)
    std::string init_fn_name;      // counter__init
    std::string resume_fn_name;    // counter__resume -> bool
    std::vector<Function::Param> params;
    std::vector<VarDecl::Item> locals;
    std::vector<YieldSite> yields;
    Type* ret_type = nullptr;
};

class CoroLowerer {
public:
    void run(FileProgram* program) {
        if (!program) return;

        // 1. Kumpulkan semua fungsi coroutine (is_coroutine == true)
        for (auto& decl : program->decls) {
            if (auto* fn = dynamic_cast<Function*>(decl.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    coros_[info.orig_name] = info;
                    generate_frame_struct(program, info);
                    generate_init_and_resume_stubs(program, info, fn);
                }
            } else if (auto* ns = dynamic_cast<NamespaceDecl*>(decl.get())) {
                run_in_items(ns->items);
            }
        }

        // 2. Rewrite ekspresi `resume expr` dan pemanggilan coroutine di seluruh program
        for (auto& decl : program->decls) {
            rewrite_node(decl.get());
        }
    }

private:
    std::unordered_map<std::string, CoroInfo> coros_;

    void run_in_items(std::vector<std::unique_ptr<Node>>& items) {
        for (auto& item : items) {
            if (auto* fn = dynamic_cast<Function*>(item.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    coros_[info.orig_name] = info;
                }
            }
        }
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

    CoroInfo analyze_coroutine(Function* fn) {
        CoroInfo info;
        info.orig_name = qname_to_flat(fn->name.get());
        info.frame_type_name = info.orig_name + "__CoroFrame";
        info.init_fn_name = info.orig_name + "__init";
        info.resume_fn_name = info.orig_name + "__resume";
        info.params = fn->params;
        info.ret_type = fn->return_types.get();

        int next_state = 1; // 0 = awal, 1..N = titik yield;, -1 = selesai
        collect_locals_and_yields(fn->body.get(), info, next_state);
        return info;
    }

    void collect_locals_and_yields(Stmt* stmt, CoroInfo& info, int& next_state) {
        if (!stmt) return;

        switch (stmt->kind) {
            case Stmt::Kind::VarDecl: {
                for (const auto& item : stmt->var_decl.items) {
                    info.locals.push_back(item);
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
                // yield di dalam while mendapat state_id unik sendiri
                collect_locals_and_yields(stmt->while_stmt.body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::DoStmt: {
                collect_locals_and_yields(stmt->do_stmt.body.get(), info, next_state);
                collect_locals_and_yields(stmt->do_stmt.catch_body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::ForIn: {
                // Loop variable juga disimpan ke frame agar hidup lintas yield di dalam loop
                VarDecl::Item loop_var;
                loop_var.name = stmt->for_in_stmt.var_name;
                loop_var.is_array = false;
                info.locals.push_back(std::move(loop_var));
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

    void generate_frame_struct(FileProgram* program, const CoroInfo& info) {
        auto sdef = std::make_unique<StructDef>();
        sdef->name = std::make_unique<QualifiedName>();
        sdef->name->parts = {info.frame_type_name};

        // Field wajib: int __state; (0 = init, 1..N = yield point, -1 = done)
        auto state_field = std::make_unique<VarDecl>();
        auto int_type = std::make_unique<Type>();
        int_type->base = std::make_unique<QualifiedName>();
        int_type->base->parts = {"int"};
        state_field->type = std::move(int_type);
        VarDecl::Item st_item;
        st_item.name = "__state";
        state_field->items.push_back(std::move(st_item));
        sdef->members.push_back(std::move(state_field));

        // Simpan parameter fungsi ke frame
        for (const auto& p : info.params) {
            auto p_decl = std::make_unique<VarDecl>();
            if (p.type) {
                p_decl->type = clone_type(p.type.get());
            }
            VarDecl::Item p_item;
            p_item.name = p.name;
            p_decl->items.push_back(std::move(p_item));
            sdef->members.push_back(std::move(p_decl));
        }

        // Simpan variabel lokal ke frame
        for (const auto& loc : info.locals) {
            auto l_decl = std::make_unique<VarDecl>();
            auto loc_t = std::make_unique<Type>();
            loc_t->base = std::make_unique<QualifiedName>();
            loc_t->base->parts = {"int"}; // fallback tipe; sesuaikan dengan hasil type-check
            l_decl->type = std::move(loc_t);
            VarDecl::Item l_item;
            l_item.name = loc.name;
            l_item.is_array = loc.is_array;
            l_decl->items.push_back(std::move(l_item));
            sdef->members.push_back(std::move(l_decl));
        }

        program->decls.push_back(std::move(sdef));
    }

    void generate_init_and_resume_stubs(FileProgram* program, const CoroInfo& info, Function* orig_fn) {
        // 1. Fungsi <name>__init(params...) -> <frame_type_name>*
        auto init_fn = std::make_unique<Function>();
        init_fn->name = std::make_unique<QualifiedName>();
        init_fn->name->parts = {info.init_fn_name};
        init_fn->is_coroutine = false;

        auto ret_ptr = std::make_unique<Type>();
        ret_ptr->base = std::make_unique<QualifiedName>();
        ret_ptr->base->parts = {info.frame_type_name};
        TypeModifier ptr_mod;
        ptr_mod.kind = TypeModifier::Kind::Pointer;
        ret_ptr->modifiers.push_back(ptr_mod);
        init_fn->return_types = std::move(ret_ptr);

        for (const auto& p : info.params) {
            Function::Param cp;
            cp.name = p.name;
            if (p.type) cp.type = clone_type(p.type.get());
            init_fn->params.push_back(std::move(cp));
        }
        init_fn->body = std::make_unique<Stmt>();
        init_fn->body->kind = Stmt::Kind::Block;
        program->decls.push_back(std::move(init_fn));

        // 2. Fungsi <name>__resume(<frame_type_name>* __coro) -> bool
        auto resume_fn = std::make_unique<Function>();
        resume_fn->name = std::make_unique<QualifiedName>();
        resume_fn->name->parts = {info.resume_fn_name};
        resume_fn->is_coroutine = false;

        auto bool_ret = std::make_unique<Type>();
        bool_ret->base = std::make_unique<QualifiedName>();
        bool_ret->base->parts = {"bool"};
        resume_fn->return_types = std::move(bool_ret);

        Function::Param self_param;
        self_param.name = "__coro";
        auto self_t = std::make_unique<Type>();
        self_t->base = std::make_unique<QualifiedName>();
        self_t->base->parts = {info.frame_type_name};
        self_t->modifiers.push_back(TypeModifier{TypeModifier::Kind::Pointer, {}, nullptr, nullptr});
        self_param.type = std::move(self_t);
        resume_fn->params.push_back(std::move(self_param));

        resume_fn->body = std::make_unique<Stmt>();
        resume_fn->body->kind = Stmt::Kind::Block;
        program->decls.push_back(std::move(resume_fn));

        (void)orig_fn;
    }

    static std::unique_ptr<Type> clone_type(const Type* t) {
        if (!t) return nullptr;
        auto out = std::make_unique<Type>();
        out->is_array = t->is_array;
        out->unsized_array = t->unsized_array;
        out->qualifiers = t->qualifiers;
        out->modifiers = t->modifiers;
        if (t->base) {
            out->base = std::make_unique<QualifiedName>();
            out->base->parts = t->base->parts;
            out->base->is_absolute = t->base->is_absolute;
        }
        return out;
    }

    void rewrite_node(Node* node) {
        if (!node) return;

        if (auto* expr = dynamic_cast<Expr*>(node)) {
            if (expr->kind == Expr::Kind::Resume && expr->resume_expr.expr) {
                // `resume c` -> panggil `<coro>__resume(c)` yang mengembalikan bool
                rewrite_node(expr->resume_expr.expr.get());
                std::string call_name = infer_resume_callee(expr->resume_expr.expr.get());
                auto call_expr = std::make_unique<Expr>();
                call_expr->kind = Expr::Kind::Postfix;
                call_expr->postfix.base = std::make_unique<Expr>();
                call_expr->postfix.base->kind = Expr::Kind::Ident;
                call_expr->postfix.base->ident = std::make_unique<QualifiedName>();
                call_expr->postfix.base->ident->parts = {call_name};

                Expr::PostfixOp call_op;
                call_op.kind = Expr::PostfixOp::Kind::Call;
                call_op.args.push_back(std::move(expr->resume_expr.expr));
                call_expr->postfix.ops.push_back(std::move(call_op));

                *expr = std::move(*call_expr);
                return;
            }

            if (expr->kind == Expr::Kind::Postfix && expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident && expr->postfix.base->ident) {
                std::string fn_name = qname_to_flat(expr->postfix.base->ident.get());
                auto it = coros_.find(fn_name);
                if (it != coros_.end() && !expr->postfix.ops.empty() &&
                    expr->postfix.ops.front().kind == Expr::PostfixOp::Kind::Call) {
                    // `T* f = func(args...)` -> `T* f = func__init(args...)`
                    expr->postfix.base->ident->parts = {it->second.init_fn_name};
                }
            }
        }

        // Rekursi ke child Stmt/Expr umum
        if (auto* st = dynamic_cast<Stmt*>(node)) {
            switch (st->kind) {
                case Stmt::Kind::Block:
                    for (auto& s : st->block.stmts) rewrite_node(s.get());
                    break;
                case Stmt::Kind::VarDecl:
                    for (auto& item : st->var_decl.items) {
                        if (item.init) rewrite_node(item.init.get());
                        for (auto& a : item.args) rewrite_node(a.get());
                    }
                    break;
                case Stmt::Kind::If:
                    if (st->if_stmt.cond) rewrite_node(st->if_stmt.cond.get());
                    if (st->if_stmt.then_block) rewrite_node(st->if_stmt.then_block.get());
                    for (auto& el : st->if_stmt.elifs) {
                        if (el.cond) rewrite_node(el.cond.get());
                        if (el.block) rewrite_node(el.block.get());
                    }
                    if (st->if_stmt.else_block) rewrite_node(st->if_stmt.else_block.get());
                    break;
                case Stmt::Kind::While:
                    if (st->while_stmt.cond) rewrite_node(st->while_stmt.cond.get());
                    if (st->while_stmt.body) rewrite_node(st->while_stmt.body.get());
                    break;
                case Stmt::Kind::ExprStmt:
                    if (st->expr_stmt) rewrite_node(st->expr_stmt.get());
                    break;
                case Stmt::Kind::Return:
                    if (st->return_values) rewrite_node(st->return_values.get());
                    break;
                default:
                    break;
            }
        }
    }

    std::string infer_resume_callee(const Expr* target) const {
        // Jika tipe statis sudah diketahui dari type-checker, gunakan `<type>__resume`.
        // Fallback default jika hanya ada satu coroutine:
        if (coros_.size() == 1) {
            return coros_.begin()->second.resume_fn_name;
        }
        (void)target;
        return "__coro_resume";
    }
};

void run(FileProgram* program) {
    coro_lower::CoroLowerer lowerer;
    lowerer.run(program);
}


} // namespace coro_lower
