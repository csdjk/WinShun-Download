#pragma once

// Only the host UI fields observed by these pipe tests. WinShun owns rendering.
struct TestWindow {
    QString focus;
    Array body;
    Object values;

    explicit TestWindow(const Object& spec)
        : focus(spec.value(u"focus"_s).toString()), body(spec.value(u"body"_s).toArray())
    {
        visit(body, {});
    }

    void visit(Array& nodes, const Object& patches)
    {
        for (qsizetype i = 0; i < nodes.size(); ++i) {
            auto item = nodes.at(i).toObject();
            const auto id = item.value(u"id"_s).toString();
            const auto patch = patches.value(id).toObject();
            for (auto it = patch.begin(); it != patch.end(); ++it)
                item.insert(it.key(), it.value());
            if (!id.isEmpty() && item.contains(u"value"_s) && !values.contains(id))
                values.insert(id, item.value(u"value"_s));
            if (item.contains(u"children"_s)) {
                auto children = item.value(u"children"_s).toArray();
                visit(children, patches);
                item.insert(u"children"_s, children);
            }
            nodes[i] = item;
        }
    }

    void update(const Object& spec)
    {
        const auto changes = spec.value(u"values"_s).toObject();
        for (auto it = changes.begin(); it != changes.end(); ++it)
            values.insert(it.key(), it.value());
        visit(body, spec.value(u"patch"_s).toObject());
    }
};
