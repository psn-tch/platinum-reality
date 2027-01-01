#include "view_options_dialog.hpp"
#include "finder_preferences.hpp"
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

namespace
{
const QList<std::pair<QString, QString>> orders{{"name", "by Name"},         {"modified", "by Date Modified"},
                                                {"created", "by Date Created"}, {"size", "by Size"},
                                                {"kind", "by Kind"},         {"label", "by Label"}};
const QList<std::pair<QString, QString>> columns{{"modified", "Date Modified"}, {"created", "Date Created"},
                                                 {"size", "Size"},              {"kind", "Kind"},
                                                 {"label", "Label"},            {"comments", "Comments"},
                                                 {"version", "Version"}};
QLabel *bold(const QString &text)
{
    auto *label = new QLabel(text);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}
// A size choice: its icon drawn at that size above its radio button.
QWidget *sizeChoice(const QIcon &icon, int pixels, QButtonGroup *group, const QString &name)
{
    auto *box = new QWidget;
    auto *layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto *picture = new QLabel;
    picture->setPixmap(icon.pixmap(pixels, pixels));
    picture->setFixedSize(34, 34);
    picture->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
    auto *radio = new QRadioButton;
    radio->setObjectName("viewOptionsSize-" + name);
    group->addButton(radio);
    radio->setProperty("value", name);
    layout->addWidget(picture, 0, Qt::AlignHCenter);
    layout->addWidget(radio, 0, Qt::AlignHCenter);
    return box;
}
} // namespace

ViewOptionsDialog::ViewOptionsDialog(const QString &folder, const QIcon &icon, const QString &kind,
                                     const QVariantMap &options, bool standard, QVariantMap standardOptions,
                                     QWidget *parent)
    : QDialog(parent), m_kind(kind), m_standardOptions(std::move(standardOptions)), m_standard(standard)
{
    setObjectName("viewOptionsDialog");
    setWindowTitle(folder + " View Options");
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    // The folder and its views.
    auto *heading = new QHBoxLayout;
    auto *picture = new QLabel;
    picture->setPixmap(icon.pixmap(32, 32));
    heading->addWidget(picture);
    auto *names = new QVBoxLayout;
    names->setSpacing(0);
    names->addWidget(new QLabel(folder));
    m_views = new QLabel;
    m_views->setObjectName("viewOptionsViews");
    names->addWidget(m_views);
    heading->addLayout(names, 1);
    layout->addLayout(heading);

    const auto noun = kind == "button" ? QString("Button") : QString("Icon");
    if (kind == "list")
    {
        auto *group = new QGroupBox("List View Options");
        auto *row = new QHBoxLayout(group);
        auto *left = new QVBoxLayout;
        m_relative = new QCheckBox("Use relative date");
        m_relative->setObjectName("viewOptionsRelativeDate");
        m_folderSizes = new QCheckBox("Calculate folder sizes");
        m_folderSizes->setObjectName("viewOptionsFolderSizes");
        left->addWidget(m_relative);
        left->addWidget(m_folderSizes);
        left->addSpacing(10);
        left->addWidget(bold("Icon Size:"));
        m_size = new QButtonGroup(this);
        auto *sizes = new QHBoxLayout;
        sizes->addWidget(sizeChoice(icon, 12, m_size, "small"));
        sizes->addWidget(sizeChoice(icon, 16, m_size, "medium"));
        sizes->addWidget(sizeChoice(icon, 32, m_size, "large"));
        sizes->addStretch();
        left->addLayout(sizes);
        left->addStretch();
        row->addLayout(left, 1);
        auto *right = new QVBoxLayout;
        right->setSpacing(2);
        right->addWidget(bold("Show Columns:"));
        for (const auto &[key, title] : columns)
        {
            auto *box = new QCheckBox(title);
            box->setObjectName("viewOptionsColumn-" + key);
            m_columns.push_back({key, box});
            right->addWidget(box);
            connect(box, &QCheckBox::toggled, this, &ViewOptionsDialog::edited);
        }
        row->addLayout(right);
        layout->addWidget(group);
        connect(m_relative, &QCheckBox::toggled, this, &ViewOptionsDialog::edited);
        connect(m_folderSizes, &QCheckBox::toggled, this, &ViewOptionsDialog::edited);
    }
    else
    {
        auto *group = new QGroupBox(noun + " View Options");
        auto *box = new QVBoxLayout(group);
        box->addWidget(bold(noun + " Arrangement:"));
        m_arrangement = new QButtonGroup(this);
        const QList<std::pair<QString, QString>> choices{{"none", "None"}, {"grid", "Always snap to grid"},
                                                          {"keep", "Keep arranged:"}};
        for (const auto &[value, title] : choices)
        {
            auto *line = new QHBoxLayout;
            line->setContentsMargins(26, 0, 0, 0);
            auto *radio = new QRadioButton(title);
            radio->setObjectName("viewOptionsArrange-" + value);
            radio->setProperty("value", value);
            m_arrangement->addButton(radio);
            line->addWidget(radio);
            if (value == "keep")
            {
                m_keepBy = new QComboBox;
                m_keepBy->setObjectName("viewOptionsKeepBy");
                for (const auto &[order, text] : orders)
                    m_keepBy->addItem(text, order);
                line->addWidget(m_keepBy);
                connect(m_keepBy, &QComboBox::currentIndexChanged, this, &ViewOptionsDialog::edited);
            }
            line->addStretch();
            box->addLayout(line);
        }
        auto *sizes = new QHBoxLayout;
        sizes->addWidget(bold(noun + " Size:"), 0, Qt::AlignBottom);
        sizes->addSpacing(12);
        m_size = new QButtonGroup(this);
        sizes->addWidget(sizeChoice(icon, 16, m_size, "small"));
        sizes->addWidget(sizeChoice(icon, 32, m_size, "large"));
        sizes->addStretch();
        box->addLayout(sizes);
        layout->addWidget(group);
        connect(m_arrangement, &QButtonGroup::buttonToggled, this, &ViewOptionsDialog::edited);
    }
    connect(m_size, &QButtonGroup::buttonToggled, this, &ViewOptionsDialog::edited);

    auto *standardRow = new QHBoxLayout;
    m_setStandard = new QPushButton("Set to Standard Views");
    m_setStandard->setObjectName("viewOptionsSetStandard");
    standardRow->addWidget(m_setStandard);
    auto *note = new QLabel("Use options from Preferences");
    standardRow->addWidget(note);
    standardRow->addStretch();
    layout->addLayout(standardRow);
    connect(m_setStandard, &QPushButton::clicked, this, [this]
    {
        display(m_standardOptions);
        m_standard = true;
        m_views->setText("<b>Views:</b> Standard");
        m_setStandard->setEnabled(false);
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    display(options);
    m_views->setText(QString("<b>Views:</b> ") + (m_standard ? "Standard" : "Custom"));
    m_setStandard->setEnabled(!m_standard);
}

void ViewOptionsDialog::display(const QVariantMap &options)
{
    m_showing = true;
    const auto checked = FinderPreferences::checkedView(m_kind, options);
    const auto choose = [](QButtonGroup *group, const QString &value)
    {
        for (auto *button : group->buttons())
            if (button->property("value").toString() == value)
                button->setChecked(true);
    };
    if (m_kind == "list")
    {
        m_relative->setChecked(checked.value("relativeDate").toBool());
        m_folderSizes->setChecked(checked.value("folderSizes").toBool());
        choose(m_size, checked.value("iconSize").toString());
        const auto shown = checked.value("columns").toMap();
        for (const auto &[key, box] : m_columns)
            box->setChecked(shown.value(key).toBool());
    }
    else
    {
        choose(m_arrangement, checked.value("arrangement").toString());
        m_keepBy->setCurrentIndex(qMax(0, m_keepBy->findData(checked.value("keepBy"))));
        choose(m_size, checked.value("size").toString());
        m_keepBy->setEnabled(checked.value("arrangement") == "keep");
    }
    m_showing = false;
}

void ViewOptionsDialog::edited()
{
    if (m_keepBy && m_arrangement->checkedButton())
        m_keepBy->setEnabled(m_arrangement->checkedButton()->property("value") == "keep");
    if (m_showing)
        return;
    // Changed here: this window has its own views now, as in 9.2.2.
    m_standard = false;
    m_views->setText("<b>Views:</b> Custom");
    m_setStandard->setEnabled(true);
}

QVariantMap ViewOptionsDialog::options() const
{
    const auto value = [](QButtonGroup *group)
    { return group->checkedButton() ? group->checkedButton()->property("value").toString() : QString(); };
    if (m_kind == "list")
    {
        QVariantMap shown;
        for (const auto &[key, box] : m_columns)
            shown.insert(key, box->isChecked());
        return FinderPreferences::checkedView("list", {{"relativeDate", m_relative->isChecked()},
                                                       {"folderSizes", m_folderSizes->isChecked()},
                                                       {"iconSize", value(m_size)},
                                                       {"columns", shown}});
    }
    return FinderPreferences::checkedView(m_kind, {{"arrangement", value(m_arrangement)},
                                                   {"keepBy", m_keepBy->currentData()},
                                                   {"size", value(m_size)}});
}
