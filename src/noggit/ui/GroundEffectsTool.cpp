#include <noggit/ActionManager.hpp>
#include <noggit/DBC.h>
#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/DetailDoodads.hpp>
#include <noggit/GroundEffectAsset.hpp>
#include <noggit/GroundEffectBrush.hpp>
#include <noggit/Selection.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/MapChunk.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/texture_set.hpp>
#include <noggit/ui/CurrentTexture.h>
#include <noggit/ui/FontAwesome.hpp>
#include <noggit/ui/GroundEffectsTool.hpp>
#include <noggit/ui/texturing_tool.hpp>
#include <noggit/ui/tools/AssetBrowser/Ui/AssetBrowser.hpp>
#include <noggit/ui/tools/PreviewRenderer/PreviewRenderer.hpp>
#include <noggit/ui/tools/UiCommon/ExtendedSlider.hpp>
#include <noggit/World.h>
#include <noggit/World.inl>
#include <noggit/Log.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <string>
#include <unordered_set>

#include <QDialog>
#include <QDockWidget>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QtWidgets/QButtonGroup>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QSpinBox>
#include <QVBoxLayout>

namespace Noggit
{
    namespace Ui
    {
        struct GroundEffectsTool::CellBrush
        {
            QPushButton* picker = nullptr;
            QRadioButton* restore = nullptr;
            QComboBox* layers = nullptr;
            QCheckBox* grid = nullptr;
            QCheckBox* mask = nullptr;
            QCheckBox* details = nullptr;
            QLabel* hover = nullptr;
            QLabel* result = nullptr;
            std::vector<GroundEffectBrush::Source> samples;
            std::optional<glm::vec3> lastPoint;
            std::optional<bool> strokeCtrl;
            unsigned changed = 0;
            // A hovered tile may unload before the next input event.
            struct Highlight { TileIndex tile; unsigned chunk; };
            struct PreviewKey
            {
                QPoint screen;
                glm::vec3 position;
                float radius;
                GroundEffectBrush::Mode mode;
                int layer;
                // Resolve live tiles on each probe. Never dereference a cached chunk.
                std::vector<std::pair<std::uintptr_t, std::uint32_t>> revisions;
                bool operator==(PreviewKey const&) const = default;
            };
            std::optional<PreviewKey> cached;
            bool unchanged(World* world, PreviewKey key)
            {
                // A 100 yd brush touches at most 8x8 chunks. Include unloaded
                // neighbours so a newly streamed tile invalidates the preview.
                auto first = [&](float p) { return std::max(0, int(std::floor((p-key.radius)/CHUNKSIZE))); };
                auto last = [&](float p) { return std::min(1023, int(std::floor((p+key.radius)/CHUNKSIZE))); };
                for (int z = first(key.position.z); z <= last(key.position.z); ++z)
                    for (int x = first(key.position.x); x <= last(key.position.x); ++x)
                    {
                        auto* tile = world->mapIndex.getTile(TileIndex(x/16, z/16));
                        auto* chunk = tile && tile->finishedLoading() && !tile->loading_failed()
                                    ? tile->getChunk(x%16, z%16) : nullptr;
                        key.revisions.emplace_back(reinterpret_cast<std::uintptr_t>(chunk),
                                                   chunk ? chunk->detailDoodadStamp() : 0u);
                    }
                if (cached && *cached == key) return true;
                cached = std::move(key);
                return false;
            }
            std::vector<Highlight> highlighted;
            void clearHighlights(World* world)
            {
                cached.reset();
                for (auto const& mark : highlighted)
                    if (world && world->mapIndex.tileLoaded(mark.tile))
                        world->mapIndex.getTile(mark.tile)->renderer()->setSkippedGrassCells(mark.chunk, 0);
                highlighted.clear();
            }
        };

        void GroundEffectsTool::setupCellBrush()
        {
            _cellBrush = std::make_unique<CellBrush>();
            auto& brush = *_cellBrush;
            setWindowTitle(tr("Grass brush"));
            setWindowFlags(Qt::Tool);
            setMinimumWidth(330);
            auto* layout = new QVBoxLayout(this);
            auto addNote = [this](QVBoxLayout* target, QString const& text)
            {
                auto* label = new QLabel(text, this);
                label->setTextFormat(Qt::PlainText);
                label->setWordWrap(true);
                auto policy = label->sizePolicy();
                policy.setHorizontalPolicy(QSizePolicy::Ignored);
                label->setSizePolicy(policy);
                target->addWidget(label);
                return label;
            };

            _brush_grup_box = new QGroupBox(tr("Grass · Shift + left drag"), this);
            auto* actions = new QVBoxLayout(_brush_grup_box);
            _paint_exclusion = new QRadioButton(tr("Remove grass and block regrowth"), _brush_grup_box);
            _paint_exclusion->setObjectName("grassExclude");
            brush.restore = new QRadioButton(tr("Allow grass again"), _brush_grup_box);
            brush.restore->setObjectName("grassRestore");
            brush.restore->setToolTip(tr("Clear the exclusion. Grass appears where the active layer has a grass set."));
            _paint_effect = new QRadioButton(tr("Add or replace grass from a layer"), _brush_grup_box);
            _paint_effect->setObjectName("grassPaint");
            _paint_exclusion->setChecked(true);
            actions->addWidget(_paint_exclusion);
            actions->addWidget(brush.restore);
            actions->addWidget(_paint_effect);
            auto* hint = addNote(actions, {});
            hint->setMinimumHeight(fontMetrics().lineSpacing() * 3);
            auto describeAction = [this, hint]
            {
                if (_paint_exclusion->isChecked())
                    hint->setText(tr("Blocks growth until restored. Ctrl + left click removes the block."));
                else if (_cellBrush->restore->isChecked())
                    hint->setText(tr("Removes the block. Grass grows if the layer has a grass set."));
                else
                    hint->setText(tr("Left click terrain to sample a layer. Paint where it exists. Blocks stay in place."));
            };
            for (auto* mode : {_paint_exclusion, brush.restore, _paint_effect})
                connect(mode, &QRadioButton::toggled, this, describeAction);
            describeAction();

            brush.picker = new QPushButton(tr("Pick grass layer"), _brush_grup_box);
            brush.picker->setObjectName("grassPicker");
            brush.picker->setCheckable(true);
            brush.picker->setToolTip(tr("Sample the next cell without changing brush mode. Esc cancels."));
            actions->addWidget(brush.picker);
            connect(brush.picker, &QPushButton::toggled, this, [this](bool on) {
                _cellBrush->picker->setText(on ? tr("Click terrain · Esc to cancel") : tr("Pick grass layer"));
                clearCellPreview();
            });
            brush.layers = new QComboBox(_brush_grup_box);
            brush.layers->setObjectName("grassSource");
            brush.layers->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            brush.layers->setMinimumContentsLength(12);
            brush.layers->addItem(tr("No layer sampled"));
            brush.layers->setEnabled(false);
            actions->addWidget(brush.layers);
            connect(brush.layers, qOverload<int>(&QComboBox::activated), this, [this](int)
            {
                cancelGrassPick();
                clearCellPreview();
                _cellBrush->result->setText(tr("Selected %1 for Add or replace.").arg(_cellBrush->layers->currentText()));
            });
            layout->addWidget(_brush_grup_box);

            _effect_radius_slider = new Tools::UiCommon::ExtendedSlider(this);
            _effect_radius_slider->setObjectName("grassRadius");
            _effect_radius_slider->setTabletSupportEnabled(false);
            _effect_radius_slider->setRange(0, 100);
            _effect_radius_slider->setSingleStep(0.5);
            _effect_radius_slider->setDecimals(2);
            _effect_radius_slider->setValue(0);
            _effect_radius_slider->setPrefix(tr("Radius (yd)"));
            layout->addWidget(_effect_radius_slider);
            auto* single = new QPushButton(tr("Paint one cell (reset radius)"), this);
            single->setObjectName("grassSingleCell");
            connect(single, &QPushButton::clicked, this, [this] { _effect_radius_slider->setValue(0); });
            layout->addWidget(single);

            auto* preview = new QGroupBox(tr("Preview"), this);
            auto* previewLayout = new QVBoxLayout(preview);
            brush.grid = new QCheckBox(tr("Show grass grid (8 × 8 per chunk)"), preview);
            brush.grid->setObjectName("grassGrid");
            brush.grid->setChecked(true);
            previewLayout->addWidget(brush.grid);
            brush.mask = new QCheckBox(tr("Show blocked and allowed cells"), preview);
            brush.mask->setObjectName("grassMask");
            brush.mask->setChecked(true);
            brush.details = new QCheckBox(tr("Show grass models"), preview);
            brush.details->setObjectName("grassDetails");
            brush.details->setChecked(_map_view->getWorld()->renderer()->_draw_detail_doodads);
            previewLayout->addWidget(brush.mask);
            auto* legend = addNote(previewLayout, tr("Red = blocked · Green = allowed · Amber = skipped by brush. Allowed cells need a grass set to grow."));
            legend->setMinimumHeight(fontMetrics().lineSpacing() * 3);
            connect(brush.mask, &QCheckBox::toggled, legend, &QWidget::setVisible);
            previewLayout->addWidget(brush.details);
            connect(brush.grid, &QCheckBox::toggled, this, [this]
            {
                updateTerrainUniformParams();
                _map_view->update();
            });
            connect(brush.mask, &QCheckBox::toggled, this, [this]
            {
                _cellBrush->clearHighlights(_map_view->getWorld());
                updateTerrainUniformParams();
                _map_view->update();
            });
            connect(brush.details, &QCheckBox::toggled, this, [this](bool visible)
            {
                _map_view->getWorld()->renderer()->_draw_detail_doodads = visible;
                _map_view->update();
            });
            brush.hover = addNote(previewLayout, tr("Move over terrain to check which cells can change."));
            brush.hover->setObjectName("grassPreview");
            brush.hover->setMinimumHeight(fontMetrics().lineSpacing() * 3);
            layout->addWidget(preview);
            brush.result = addNote(layout, tr("Changes affect cells only. Undo with Ctrl + Z."));
            brush.result->setObjectName("grassResult");
            brush.result->setMinimumHeight(fontMetrics().lineSpacing() * 4);
            layout->addStretch();
        }

        GroundEffectsTool::GroundEffectsTool(texturing_tool* texturing_tool, MapView* map_view, QWidget* parent)
            : QWidget(parent, Qt::Window), _texturing_tool(texturing_tool), _map_view(map_view)
        {
            auto* app = Application::NoggitApplication::instance();
            if (app->hasClientData() && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL)
            {
                setupCellBrush();
                return;
            }
            setWindowTitle(QObject::tr("Ground Effects Tool"));
            setMinimumSize(750, 600);
            // Qt::Tool keeps the window above the noggit main window only;
            // WindowStaysOnTopHint would be OS-global topmost (covers other
            // apps and the exit confirmation dialog)
            setWindowFlags(Qt::Tool);
            setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            QHBoxLayout* main_layout = new QHBoxLayout(this);
            QVBoxLayout* left_side_layout = new QVBoxLayout(this);
            QVBoxLayout* right_side_layout = new QVBoxLayout(this);
            main_layout->addLayout(left_side_layout);
            main_layout->addLayout(right_side_layout);

            // Render modes.
            {
                _render_group_box = new QGroupBox(QObject::tr("Render Mode"), this);
                _render_group_box->setCheckable(true);
                _render_group_box->setChecked(true);
                left_side_layout->addWidget(_render_group_box);

                auto render_layout(new QGridLayout(_render_group_box));
                _render_group_box->setLayout(render_layout);

                _render_type_group = new QButtonGroup(_render_group_box);

                _render_active_sets = new QRadioButton(QObject::tr("Effect Id/Set"), this);
                _render_active_sets->setToolTip(QObject::tr("Render all the loaded effect sets for this texture in matching colors"));
                _render_type_group->addButton(_render_active_sets);
                render_layout->addWidget(_render_active_sets, 0, 0);

                // _render_exclusion_map = new QRadioButton("Doodads Disabled", this);
                // _render_exclusion_map->setToolTip("Render chunk units where effect doodads are disabled as white, rest as black");
                // _render_type_group->addButton(_render_exclusion_map);
                // render_layout->addWidget(_render_exclusion_map, 0, 1);

                // If chunk contains Texture/Effect : Render as green or red if the effect layer is active or not.
                _render_placement_map = new QRadioButton(QObject::tr("Selected Texture state"), this);
                _render_placement_map->setToolTip("Render chunk unit as red if texture is present in the chunk and NOT the current \
                active layer, render as green if it's active. \nThis defines which of the 4 textures' set is currently active,\
                this is determined by which has the highest opacity.");
                _render_type_group->addButton(_render_placement_map);
                render_layout->addWidget(_render_placement_map, 0, 1);

                _render_active_sets->setChecked(true);
            }

            _chkbox_merge_duplicates = new QCheckBox(QObject::tr("Ignore duplicates"), this);
            _chkbox_merge_duplicates->setChecked(true);
            left_side_layout->addWidget(_chkbox_merge_duplicates);

            auto button_scan_adt = new QPushButton(QObject::tr("Scan for sets in curr tile"), this);
            left_side_layout->addWidget(button_scan_adt);

            auto button_scan_adt_loaded = new QPushButton(QObject::tr("Scan for sets in loaded Tiles"), this);
            left_side_layout->addWidget(button_scan_adt_loaded);

            auto button_load_all_dbc = new QPushButton(QObject::tr("Load all sets from DBC"), this);
            button_load_all_dbc->setToolTip(QObject::tr("Adds every GroundEffectTexture.dbc record to the list, not just the ones found by scanning."));
            left_side_layout->addWidget(button_load_all_dbc);

            // Selection.
            auto selection_group = new QGroupBox(QObject::tr("Effect Set Selection"), this);
            selection_group->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
            left_side_layout->addWidget(selection_group);
            auto selection_layout(new QVBoxLayout(selection_group));
            selection_group->setLayout(selection_layout);

            auto set_buttons_widget = new QWidget(this);
            auto set_buttons_layout = new QHBoxLayout(set_buttons_widget);
            set_buttons_layout->setContentsMargins(0, 0, 0, 0);
            selection_layout->addWidget(set_buttons_widget);

            auto button_create_new = new QPushButton(QObject::tr("Create New"), this);
            set_buttons_layout->addWidget(button_create_new);

            auto button_duplicate = new QPushButton(QObject::tr("Duplicate"), this);
            button_duplicate->setToolTip(QObject::tr("Copies the selected set into a new unsaved set to edit from."));
            set_buttons_layout->addWidget(button_duplicate);

            auto button_delete = new QPushButton(QObject::tr("Delete"), this);
            button_delete->setToolTip("Removes the selected set's GroundEffectTexture record from the dbc.\
            \nChunks still referencing the id simply spawn nothing, like the client with a missing record.");
            set_buttons_layout->addWidget(button_delete);

            connect(button_create_new, &QPushButton::clicked, [this]() { createNewSet(); });
            connect(button_duplicate, &QPushButton::clicked, [this]() { duplicateSelectedSet(); });
            connect(button_delete, &QPushButton::clicked, [this]() { deleteSelectedSet(); });

            _effect_sets_list = new QListWidget(this);
            selection_layout->addWidget(_effect_sets_list);
            _effect_sets_list->setViewMode(QListView::ListMode);
            _effect_sets_list->setSelectionMode(QAbstractItemView::SelectionMode::SingleSelection);
            _effect_sets_list->setSelectionBehavior(QAbstractItemView::SelectItems);
            _effect_sets_list->setUniformItemSizes(true);
            _effect_sets_list->setFixedHeight(160);
            _effect_sets_list->setIconSize(QSize(20, 20));

            // Effect settings.
            {
                auto settings_group = new QGroupBox(QObject::tr("Selected Set Settings"), this);
                settings_group->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
                right_side_layout->addWidget(settings_group);
                auto settings_layout(new QFormLayout(settings_group));
                settings_group->setLayout(settings_layout);

                auto set_help_label = new QLabel(QObject::tr("A ground Effect Set contains up to 4 different doodads.\nTerrain Type is used for footprints and sounds."));
                settings_layout->addRow(set_help_label);

                _object_list = new QListWidget(this);
                _object_list->setItemAlignment(Qt::AlignCenter);
                _object_list->setViewMode(QListView::IconMode);
                _object_list->setWrapping(false);
                _object_list->setIconSize(QSize(100, 100));
                _object_list->setFlow(QListWidget::LeftToRight);
                _object_list->setSelectionMode(QAbstractItemView::SingleSelection);
                _object_list->setAcceptDrops(false);
                _object_list->setMovement(QListView::Movement::Static);
                _object_list->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
                _object_list->setFixedWidth(_object_list->iconSize().width() * 4 + 40); //  padding-right: 10px * 4
                _object_list->setFixedHeight(_object_list->iconSize().height() + 20);

                settings_layout->addRow(_object_list);
                for (int i = 0; i < 4; i++)
                {
                    QListWidgetItem* list_item = new QListWidgetItem(_object_list);
                    list_item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
                    list_item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::plus));
                    list_item->setText(STRING_EMPTY_DISPLAY);
                    list_item->setToolTip("");
                    _object_list->addItem(list_item);
                }

                // One weight per doodad slot, aligned under the icons.
                auto weights_widget = new QWidget(this);
                auto weights_layout = new QHBoxLayout(weights_widget);
                weights_layout->setContentsMargins(0, 0, 0, 0);
                for (int i = 0; i < 4; i++)
                {
                    _weight_spinboxes[i] = new QSpinBox(this);
                    _weight_spinboxes[i]->setRange(0, 100);
                    _weight_spinboxes[i]->setValue(1);
                    _weight_spinboxes[i]->setPrefix("Weight : ");
                    _weight_spinboxes[i]->setToolTip(QObject::tr("Relative chance of this doodad being picked for a placement."));
                    _weight_spinboxes[i]->setFixedWidth(_object_list->iconSize().width());
                    weights_layout->addWidget(_weight_spinboxes[i]);

                    connect(_weight_spinboxes[i], qOverload<int>(&QSpinBox::valueChanged),
                        [this](int) { updateWeightShares(); });
                }
                weights_layout->addStretch();
                settings_layout->addRow(weights_widget);

                // The share of the client's 16-slot spawn table each slot really
                // gets - weights are not straight percentages.
                auto shares_widget = new QWidget(this);
                auto shares_layout = new QHBoxLayout(shares_widget);
                shares_layout->setContentsMargins(0, 0, 0, 0);
                for (int i = 0; i < 4; i++)
                {
                    _weight_share_labels[i] = new QLabel("-", this);
                    _weight_share_labels[i]->setAlignment(Qt::AlignHCenter);
                    _weight_share_labels[i]->setToolTip("The slot's actual share of the client's 16-entry spawn table\
                    \nbuilt from the weights. \"empty\" table entries spawn nothing.");
                    _weight_share_labels[i]->setFixedWidth(_object_list->iconSize().width());
                    shares_layout->addWidget(_weight_share_labels[i]);
                }
                shares_layout->addStretch();
                settings_layout->addRow(shares_widget);

                _preview_renderer = new Tools::PreviewRenderer(_object_list->iconSize().width(),
                    _object_list->iconSize().height(),
                    Noggit::NoggitRenderContext::GROUND_EFFECT_PREVIEW, this);
                _preview_renderer->setVisible(false);
                // Initialize renderer.
                auto const preview_model = std::string("world/wmo/azeroth/buildings/human_farm/farm.wmo");

                try
                {
                  _preview_renderer->setModelOffscreen(preview_model);
                  _preview_renderer->renderToPixmap();
                }
                catch (std::exception const& e)
                {
                  LogError << "GroundEffectsTool preview render failed for " << preview_model
                    << ": " << e.what() << std::endl;
                }
                catch (...)
                {
                  LogError << "GroundEffectsTool preview render failed for " << preview_model
                    << " with unknown exception" << std::endl;
                }

                // Disable this if no active doodad. 
                // Density: 0 → 8. > 24 → 24. This value is for the amount of doodads and on higher values for coverage.
                // Till an amount of around 24 it just increases the amount.After this the doodads begin to group.
                // In WOTLK, only 4 entries out of 25k use more than 20.In retail only 5 use more than 25. 16 or less seems standard
                // TODO : If we end up limiting, a slider could be more apropriate.
                _spinbox_doodads_amount = new QSpinBox(this);
                _spinbox_doodads_amount->setRange(0, 24);
                _spinbox_doodads_amount->setValue(8);
                settings_layout->addRow(QObject::tr("Doodads amount : "), _spinbox_doodads_amount);
                _cbbox_terrain_type = new QComboBox(this);
                settings_layout->addRow(QObject::tr("Terrain Type"), _cbbox_terrain_type);

                for (auto it = gTerrainTypeDB.begin(); it != gTerrainTypeDB.end(); ++it)
                {
                    auto terrain_type_record = *it;

                    _cbbox_terrain_type->addItem(QString(terrain_type_record.getString(TerrainTypeDB::TerrainDesc)),
                        QVariant(terrain_type_record.getUInt(TerrainTypeDB::TerrainId)));
                }

                auto button_save_settings = new QPushButton(QObject::tr("Save Set"), this);
                settings_layout->addRow(button_save_settings);
                button_save_settings->setBaseSize(button_save_settings->size() / 2.0);

                connect(button_save_settings, &QPushButton::clicked, [this]() { saveSelectedSet(); });
            }


            // Apply group.
            auto apply_group = new QGroupBox(QObject::tr("Apply Ground Effect"), this);
            right_side_layout->addWidget(apply_group);

            auto apply_layout(new QVBoxLayout(apply_group));
            apply_group->setLayout(apply_layout);

            // Generate modes.
            {
                auto buttons_layout(new QGridLayout(this));
                apply_layout->addLayout(buttons_layout);

                _generate_type_group = new QButtonGroup(apply_group);

                auto generate_effect_zone = new QRadioButton(QObject::tr("Current Zone"), this);
                generate_effect_zone->setToolTip(QObject::tr("Only affects currently LOADED tiles of the zone; undoable.\nCheck \"Include unloaded tiles\" to sweep the whole zone on disk."));
                _generate_type_group->addButton(generate_effect_zone, 0);
                buttons_layout->addWidget(generate_effect_zone, 0, 0);

                auto generate_effect_area = new QRadioButton(QObject::tr("Current Area (Subzone)"), this);
                generate_effect_area->setToolTip(QObject::tr("Only affects currently LOADED tiles of the area; undoable.\nCheck \"Include unloaded tiles\" to sweep the whole area on disk."));
                _generate_type_group->addButton(generate_effect_area, 1);
                buttons_layout->addWidget(generate_effect_area, 0, 1);

                auto generate_effect_adt = new QRadioButton(QObject::tr("Current ADT (Tile)"), this);
                generate_effect_adt->setToolTip(QObject::tr("The tile under the camera; undoable."));
                _generate_type_group->addButton(generate_effect_adt, 2);
                buttons_layout->addWidget(generate_effect_adt, 1, 0);

                auto generate_effect_global = new QRadioButton(QObject::tr("Global (Entire Map)"), this);
                generate_effect_global->setToolTip(QObject::tr("Sweeps all 64x64 ADTs on disk. Changed tiles are written immediately; NOT undoable."));
                _generate_type_group->addButton(generate_effect_global, 3);
                buttons_layout->addWidget(generate_effect_global, 1, 1);

                generate_effect_zone->setChecked(true);
                generate_effect_zone->setAutoExclusive(true);
            }

            _apply_override_cb = new QCheckBox(QObject::tr("Override"), this);
            _apply_override_cb->setToolTip(QObject::tr("If the texture already had a ground effect, replace it."));
            _apply_override_cb->setChecked(true);
            apply_layout->addWidget(_apply_override_cb);

            _scope_disk_sweep_cb = new QCheckBox(QObject::tr("Include unloaded tiles (disk sweep)"), this);
            _scope_disk_sweep_cb->setToolTip("Zone/Area scope: sweeps every ADT of the map on disk instead of only loaded tiles,\
            \nkeeping chunks whose area matches. Changed tiles are written immediately; NOT undoable.");
            _scope_disk_sweep_cb->setChecked(false);
            apply_layout->addWidget(_scope_disk_sweep_cb);

            // In-world preview of the detail doodads the client would generate.
            {
                auto preview_group = new QGroupBox(QObject::tr("Render Detail Doodads"), this);
                preview_group->setCheckable(true);
                auto* renderer = _map_view->getWorld()->renderer();
                preview_group->setChecked(renderer->_draw_detail_doodads);
                preview_group->setToolTip("Preview ground details generated from the terrain layers and client data.\
                \nStays active until unchecked, even with this window closed.");
                right_side_layout->addWidget(preview_group);

                auto preview_layout(new QFormLayout(preview_group));
                preview_group->setLayout(preview_layout);

                auto preview_density_spin = new QSpinBox(this);
                preview_density_spin->setRange(16, 256);
                preview_density_spin->setValue(renderer->_detail_doodad_density);
                preview_density_spin->setToolTip(QObject::tr("Number of cell picks per chunk (groundEffectDensity)."));
                preview_layout->addRow(QObject::tr("Density : "), preview_density_spin);

                auto preview_distance_spin = new QSpinBox(this);
                preview_distance_spin->setRange(0, 2000);
                preview_distance_spin->setValue(static_cast<int>(renderer->_detail_doodad_distance));
                preview_distance_spin->setToolTip(QObject::tr("Draw distance in yards (groundEffectDist)."));
                preview_layout->addRow(QObject::tr("Draw distance : "), preview_distance_spin);

                connect(preview_group, &QGroupBox::clicked, [this](bool checked)
                    {
                        _map_view->getWorld()->renderer()->_draw_detail_doodads = checked;
                    });
                connect(preview_density_spin, qOverload<int>(&QSpinBox::valueChanged), [this](int value)
                    {
                        _map_view->getWorld()->renderer()->_detail_doodad_density = value;
                    });
                connect(preview_distance_spin, qOverload<int>(&QSpinBox::valueChanged), [this](int value)
                    {
                        _map_view->getWorld()->renderer()->_detail_doodad_distance = static_cast<float>(value);
                    });
            }

            auto button_generate = new QPushButton(QObject::tr("Apply to Texture"), this);
            apply_layout->addWidget(button_generate);

            connect(button_generate, &QPushButton::clicked, [this]() { applySelectedSet(); });

            auto button_clear = new QPushButton(QObject::tr("Clear Effects"), this);
            button_clear->setToolTip("Removes ground effect assignments (e.g. Blizzard's) at the selected scope.\
            \nBy default only from the selected texture's layers; check \"All textures\" to strip every layer.");
            apply_layout->addWidget(button_clear);

            _clear_all_textures_cb = new QCheckBox(QObject::tr("All textures"), this);
            _clear_all_textures_cb->setToolTip(QObject::tr("Clear the effects of every texture layer, not just the selected texture."));
            _clear_all_textures_cb->setChecked(false);
            apply_layout->addWidget(_clear_all_textures_cb);

            connect(button_clear, &QPushButton::clicked, [this]() { clearEffectsAtScope(); });

            // Brush modes.
            {
                _brush_grup_box = new QGroupBox(QObject::tr("Brush Mode"), this);
                _brush_grup_box->setCheckable(true);
                _brush_grup_box->setChecked(false);
                left_side_layout->addWidget(_brush_grup_box);

                QVBoxLayout* brush_layout = new QVBoxLayout(_brush_grup_box);
                _brush_grup_box->setLayout(brush_layout);

                QHBoxLayout* brush_buttons_layout = new QHBoxLayout(_brush_grup_box);
                brush_layout->addLayout(brush_buttons_layout);
                _brush_type_group = new QButtonGroup(_brush_grup_box);

                _paint_effect = new QRadioButton(QObject::tr("Paint Effect"), this);
                _brush_type_group->addButton(_paint_effect);
                brush_buttons_layout->addWidget(_paint_effect);
                _paint_exclusion = new QRadioButton(QObject::tr("Paint Exclusion"), this);
                _brush_type_group->addButton(_paint_exclusion);
                brush_buttons_layout->addWidget(_paint_exclusion);

                _paint_effect->setChecked(true);
                _paint_effect->setAutoExclusive(true);

                brush_layout->addWidget(new QLabel(QObject::tr("Radius:"), _brush_grup_box));
                _effect_radius_slider = new Noggit::Ui::Tools::UiCommon::ExtendedSlider(_brush_grup_box);
                _effect_radius_slider->setPrefix("");
                _effect_radius_slider->setRange(0, 1000);
                _effect_radius_slider->setDecimals(2);
                _effect_radius_slider->setValue(_texturing_tool->texture_brush().getRadius());
                brush_layout->addWidget(_effect_radius_slider);
            }
            left_side_layout->addSpacerItem(new QSpacerItem(20, 40, QSizePolicy::Minimum, QSizePolicy::Expanding));

            connect(_render_group_box, &QGroupBox::clicked,
                [this](bool checked)
                {
                    // Checks if it is checked.
                    updateTerrainUniformParams(); 
                });

            connect(_render_active_sets, &QRadioButton::clicked,
                [this](bool checked)
                {
                    updateTerrainUniformParams();
                });

            connect(_render_placement_map, &QRadioButton::clicked,
                [this](bool checked)
                {
                    updateTerrainUniformParams();
                });

            // connect(_render_exclusion_map, &QRadioButton::clicked,
            //     [this](bool checked)
            //     {
            //         updateTerrainUniformParams();
            //     });

            connect(_brush_grup_box, &QGroupBox::clicked,
                [this](bool checked)
                {
                    updateTerrainUniformParams();
                });

            connect(_paint_effect, &QRadioButton::clicked,
                [this](bool checked)
                {
                    updateTerrainUniformParams();
                });

            connect(_paint_exclusion, &QRadioButton::clicked,
                 [this](bool checked)
                 {
                     updateTerrainUniformParams();
                 });

            // Get list of ground effect id this texture uses in this ADT.
            connect(button_scan_adt, &QPushButton::clicked
                , [=]()
                {
                    _loaded_effects.clear();
                    scanTileForEffects(TileIndex(_map_view->getCamera()->position));
                    updateSetsList();
                }
            );

            connect(button_scan_adt_loaded, &QPushButton::clicked
                , [=]()
                {
                    _loaded_effects.clear();

                    for (MapTile* tile : _map_view->getWorld()->mapIndex.loaded_tiles())
                    {
                        scanTileForEffects(TileIndex(tile->index));
                    }
                    updateSetsList();
                }
            );

            // appends to whatever is listed instead of replacing scan results
            connect(button_load_all_dbc, &QPushButton::clicked
                , [=]()
                {
                    std::unordered_set<unsigned int> known_ids;
                    known_ids.reserve(_loaded_effects.size());
                    for (auto const& effect : _loaded_effects)
                    {
                        known_ids.insert(effect.ID);
                    }

                    for (auto it = gGroundEffectTextureDB.begin(); it != gGroundEffectTextureDB.end(); ++it)
                    {
                        unsigned int const id = it->getUInt(GroundEffectTextureDB::ID);
                        if (known_ids.contains(id))
                        {
                            continue;
                        }

                        ground_effect_set set;
                        set.load_from_id(id);
                        if (!set.empty())
                        {
                            _loaded_effects.push_back(set);
                        }
                    }
                    updateSetsList();
                }
            );

            QObject::connect(_effect_sets_list, &QListWidget::itemSelectionChanged, [this]()
              {
                    auto effect = getSelectedGroundEffect();
                    if (!effect.has_value())
                    {
                        return;
                    }
                    setActiveGroundEffect(effect.value());
                });

            // TODO fix this shit
            // for (int i = 0; i < 4; i++)
            // {
            //     connect(_button_effect_doodad[i], &QPushButton::clicked
            //         , [=]()
            //         {
            //             active_doodad_widget = i;
            //             _map_view->getAssetBrowserWidget()->set_browse_mode(Tools::AssetBrowser::asset_browse_mode::detail_doodads);
            //             _map_view->getAssetBrowser()->setVisible(true);
            //         }
            //     );
            // }

            connect(_object_list, &QListWidget::itemClicked, this, [=](QListWidgetItem* item)
                {
                    _map_view->getAssetBrowserWidget()->set_browse_mode(Tools::AssetBrowser::asset_browse_mode::detail_doodads);
                    _map_view->getAssetBrowser()->setVisible(true);
                }
            );

            _object_list->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(_object_list, &QWidget::customContextMenuRequested, this, [=](QPoint const& pos)
                {
                    QListWidgetItem* item = _object_list->itemAt(pos);
                    if (!item)
                        return;

                    QMenu menu(_object_list);
                    QAction* clear_action = menu.addAction(QObject::tr("Clear slot"));
                    if (menu.exec(_object_list->mapToGlobal(pos)) == clear_action)
                    {
                        item->setText(STRING_EMPTY_DISPLAY);
                        item->setToolTip("");
                        updateDoodadPreviewRender(_object_list->row(item));
                        updateWeightShares();
                    }
                }
            );

            using AssetBrowser = Noggit::Ui::Tools::AssetBrowser::Ui::AssetBrowserWidget;
            connect(map_view->getAssetBrowserWidget(), &AssetBrowser::selectionChanged, this, [=](std::string const& path) {
                if (isVisible()) setDoodadSlotFromBrowser(path.c_str());
                });

            loadProjectSetRegistry();
            updateSetsList();
        }

        void GroundEffectsTool::pickCellSource(glm::vec3 const& position)
        {
            auto& brush = *_cellBrush;
            auto cell = _map_view->getWorld()->groundEffectCellAt(position);
            decltype(brush.samples) samples;
            GroundEffectBrush::Source active;
            if (cell)
            {
                auto* textures = cell->chunk->getTextureSet();
                samples = textures->groundEffectSources(cell->x, cell->z);
                auto slot = textures->getDoodadActiveLayerIdAt(cell->x, cell->z);
                if (slot < textures->num())
                    active = textures->groundEffectSource(slot);
            }
            brush.samples.clear();
            brush.layers->clear();
            if (samples.empty())
            {
                brush.layers->addItem(tr("No layer sampled"));
                brush.layers->setEnabled(false);
                brush.result->setText(tr("No unique grass layer here. Pick another cell."));
                return;
            }

            brush.samples = std::move(samples);
            brush.layers->setEnabled(true);
            for (auto const& source : brush.samples)
            {
                auto path = QString::fromStdString(source.texture).replace('\\', '/');
                auto name = path.isEmpty() ? tr("File %1").arg(source.fileDataID) : QFileInfo(path).fileName();
                brush.layers->addItem(tr("Set %1  ·  %2").arg(source.effectID).arg(name));
                int const index = brush.layers->count() - 1;
                brush.layers->setItemData(index, path, Qt::ToolTipRole);
                if (active == source)
                    brush.layers->setCurrentIndex(index);
            }
            brush.result->setText((_paint_effect->isChecked()
                ? tr("Picked %1. Shift + drag to paint. Blocks stay in place.")
                : tr("Picked %1. Choose Add or replace to paint this layer."))
                .arg(brush.layers->currentText()));
        }

        bool GroundEffectsTool::cancelGrassPick()
        {
            if (!_cellBrush || !_cellBrush->picker->isChecked()) return false;
            _cellBrush->picker->setChecked(false);
            return true;
        }

        void GroundEffectsTool::clearCellPreview()
        {
            if (!_cellBrush) return;
            _cellBrush->clearHighlights(_map_view->getWorld());
            if (_cellBrush->hover) _cellBrush->hover->clear();
        }

        void GroundEffectsTool::finishCellStroke()
        {
            if (!_cellBrush || !_cellBrush->strokeCtrl.has_value())
                return;
            _cellBrush->strokeCtrl.reset();
            _cellBrush->lastPoint.reset();
            if (NOGGIT_CUR_ACTION && (NOGGIT_CUR_ACTION->getFlags() & ActionFlags::eCHUNK_GROUND_EFFECT))
                NOGGIT_ACTION_MGR->endAction();
        }

        void GroundEffectsTool::visitCell(QPoint const& screen, CellInput input, bool ctrl)
        {
            using GroundEffectBrush::Mode;
            auto& brush = *_cellBrush;
            if (brush.picker->isChecked() && input == CellInput::Press)
                input = CellInput::Pick;
            if (input == CellInput::Pick && !brush.picker->isChecked() && !_paint_effect->isChecked())
                input = CellInput::Preview;
            bool const preview = input == CellInput::Preview;
            if (input == CellInput::Drag && brush.strokeCtrl != ctrl)
            {
                finishCellStroke();
                return;
            }
            if (input == CellInput::Press)
            {
                finishCellStroke();
                brush.changed = 0;
                brush.strokeCtrl = ctrl;
            }
            auto* feedback = preview ? brush.hover : brush.result;
            if (!preview) clearCellPreview();
            // Recast at the event position. The viewport retains its last valid cursor over sky.
            auto hits = _map_view->intersect_result(true, screen);
            auto const* terrain = hits.empty() ? nullptr : std::get_if<selected_chunk_type>(&hits.front().second);
            if (!terrain || !_map_view->rect().contains(screen))
            {
                brush.lastPoint.reset();
                brush.clearHighlights(_map_view->getWorld());
                feedback->setText(tr("Point at loaded terrain."));
                return;
            }
            glm::vec3 const position = terrain->position;
            if (input == CellInput::Pick)
            {
                cancelGrassPick();
                pickCellSource(position);
                return;
            }

            if (brush.picker->isChecked())
            {
                feedback->setText(tr("Click a grass cell to sample it."));
                return;
            }
            if (ctrl && !_paint_exclusion->isChecked())
            {
                brush.clearHighlights(_map_view->getWorld());
                feedback->setText(tr("Use Shift + left click for this mode. Ctrl restores only in Remove mode."));
                return;
            }
            Mode const mode = _paint_effect->isChecked() ? Mode::Source
                               : ctrl || brush.restore->isChecked() ? Mode::Restore : Mode::Exclude;
            GroundEffectBrush::Source source;
            if (mode == Mode::Source)
            {
                int const index = brush.layers->currentIndex();
                if (index < 0 || static_cast<std::size_t>(index) >= brush.samples.size())
                {
                    brush.clearHighlights(_map_view->getWorld());
                    feedback->setText(tr("Left click terrain to pick a grass layer first."));
                    return;
                }
                source = brush.samples[index];
            }
            if (!preview && NOGGIT_CUR_ACTION && !(NOGGIT_CUR_ACTION->getFlags() & ActionFlags::eCHUNK_GROUND_EFFECT))
                return;
            auto startAction = [this, ctrl]
            {
                NOGGIT_ACTION_MGR->beginAction(_map_view, ActionFlags::eCHUNK_GROUND_EFFECT,
                    ActionModalityControllers::eLMB | (ctrl ? ActionModalityControllers::eCTRL : ActionModalityControllers::eSHIFT));
            };
            auto* world = _map_view->getWorld();
            float const size = radius();
            if (preview && brush.unchanged(world, {screen, position, size, mode, brush.layers->currentIndex(), {}}))
                return;
            GroundEffectBrush::Result result;
            auto previous = std::move(brush.highlighted);
            brush.highlighted.clear();
            auto highlight = [&brush](MapChunk* chunk, std::uint64_t skipped)
            {
                if (!brush.mask->isChecked()) return;
                unsigned const index = chunk->px * 16u + chunk->py;
                chunk->mt->renderer()->setSkippedGrassCells(index, skipped);
                brush.highlighted.push_back({chunk->mt->index, index});
            };
            if (preview)
            {
                result = world->paintGroundEffectCells(position, size, mode, source, true, {}, highlight);
            }
            else
            {
                // Fill gaps between mouse samples, without bridging discontinuous terrain hits.
                auto const start = brush.lastPoint.value_or(position);
                auto const offset = position - start;
                float const length = std::hypot(offset.x, offset.z);
                float const spacing = std::max(UNITSIZE * 0.5f, size * 0.5f);
                int const steps = length > CHUNKSIZE * 2.f ? 1 : std::max(1, static_cast<int>(std::ceil(length / spacing)));
                for (int step = 1; step <= steps; ++step)
                {
                    auto const point = step == steps ? position : start + offset * (float(step) / steps);
                    // Display just the current footprint, not the intermediate drag samples.
                    if (step == steps)
                        result = world->paintGroundEffectCells(point, size, mode, source, false, startAction, highlight);
                    else
                        result = world->paintGroundEffectCells(point, size, mode, source, false, startAction);
                    brush.changed += result.changed;
                }
                brush.lastPoint = position;
                _map_view->update();
            }

            for (auto const& old : previous)
                if (world->mapIndex.tileLoaded(old.tile)
                    && std::none_of(brush.highlighted.begin(), brush.highlighted.end(), [&](auto const& mark) {
                        return mark.tile == old.tile && mark.chunk == old.chunk;
                    }))
                    world->mapIndex.getTile(old.tile)->renderer()->setSkippedGrassCells(old.chunk, 0);
            QStringList status;
            if (preview)
            {
                if (auto cell = world->groundEffectCellAt(position))
                {
                    auto* textures = cell->chunk->getTextureSet();
                    auto const slot = textures->getDoodadActiveLayerIdAt(cell->x, cell->z);
                    auto const active = slot < textures->num() ? textures->groundEffectSource(slot) : GroundEffectBrush::Source{};
                    QString const state = textures->getDoodadDisabledAt(cell->x, cell->z) ? tr("excluded") : tr("allowed");
                    status << tr("Cell %1, %2  ·  %3  ·  %4").arg(cell->x).arg(cell->z).arg(state)
                        .arg(active.valid() ? tr("set %1").arg(active.effectID) : tr("no set"));
                }
                status << tr("%1 cells would change").arg(result.changed);
            }
            else
            {
                status << tr("Changed this stroke — %1 cells").arg(brush.changed);
            }
            QStringList reasons;
            if (result.unchanged) reasons << tr("%1 already set").arg(result.unchanged);
            if (result.blocked) reasons << tr("%1 excluded").arg(result.blocked);
            if (result.missing) reasons << tr("%1 missing layer or set").arg(result.missing);
            if (result.uncovered) reasons << tr("%1 without texture coverage").arg(result.uncovered);
            if (result.ambiguous) reasons << tr("%1 duplicate layers").arg(result.ambiguous);
            if (result.unsupported) reasons << tr("%1 unsupported").arg(result.unsupported);
            if (result.unloaded) reasons << tr("%1 unloaded tiles").arg(result.unloaded);
            if (!reasons.empty())
                status << tr("Under brush — %1").arg(reasons.join(", "));
            feedback->setText(status.join("\n"));
        }

        void GroundEffectsTool::updateTerrainUniformParams()
        {
            if (_map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffectid_overlay != render_active_sets_overlay())
            {
                _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffectid_overlay = render_active_sets_overlay();
                _map_view->getWorld()->renderer()->markTerrainParamsUniformBlockDirty();
            }
            if (_map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffect_layerid_overlay != render_placement_map_overlay())
            {
                _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffect_layerid_overlay = render_placement_map_overlay();
                _map_view->getWorld()->renderer()->markTerrainParamsUniformBlockDirty();
            }
            // Terrain overlay bits: legacy 1, Retail permissions 2, cell boundaries 4.
            int overlay = render_exclusion_map_overlay() ? (_cellBrush ? 2 : 1) : 0;
            if (_cellBrush && isVisible() && _cellBrush->grid->isChecked())
                overlay |= 4;
            if (_map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_noeffectdoodad_overlay != overlay)
            {
                _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_noeffectdoodad_overlay = overlay;
                _map_view->getWorld()->renderer()->markTerrainParamsUniformBlockDirty();
            }
        }

        void GroundEffectsTool::scanTileForEffects(TileIndex tile_index)
        {
            std::string active_texture = _texturing_tool->_current_texture->filename();

            if (active_texture.empty() || active_texture == "tileset\\generic\\black.blp")
            {
                return;
            }    

            // could use a map to store number of users.
            // std::unordered_set<unsigned int> texture_effect_ids;
            // std::unordered_map<unsigned int, int> texture_effect_ids;

            MapTile* tile(_map_view->getWorld()->mapIndex.getTile(tile_index));
            if (!tile || !tile->finishedLoading())
            {
                return;
            }

            for (int x = 0; x < 16; x++)
            {
                for (int y = 0; y < 16; y++)
                {
                    auto chunk = tile->getChunk(x, y);
                    for (int layer_id = 0; layer_id < chunk->getTextureSet()->num(); layer_id++)
                    {
                        auto texture_name = chunk->getTextureSet()->filename(layer_id);
                        if (texture_name == active_texture)
                        {
                            unsigned int const effect_id = chunk->getTextureSet()->getEffectForLayer(layer_id);

                            if (effect_id && !(effect_id == 0xFFFFFFFF))
                            {
                                ground_effect_set ground_effect;

                                if (_ground_effect_cache.contains(effect_id)) {
                                    ground_effect = _ground_effect_cache.at(effect_id);
                                }
                                else {
                                    ground_effect.load_from_id(effect_id);
                                    _ground_effect_cache[effect_id] = ground_effect;
                                }

                                if (ground_effect.empty())
                                    continue;

                                bool is_duplicate = false;

                                for (int i = 0; i < _loaded_effects.size(); i++)
                                    // for (auto& effect_set : _loaded_effects)
                                {
                                    auto effect_set = &_loaded_effects[i];
                                    // always filter identical ids
                                    if (effect_id == effect_set->ID
                                        || (_chkbox_merge_duplicates->isChecked() && ground_effect == effect_set))
                                    {
                                        is_duplicate = true;
                                        // _duplicate_effects[i].push_back(ground_effect); // mapped by loaded index, could use effect id ?
                                        break;
                                    }
                                }
                                if (!is_duplicate)
                                {
                                    _loaded_effects.push_back(ground_effect);
                                    // give it a name
                                    // Area is probably useless if we merge since duplictes are per area.
                                    _loaded_effects.back().Name += " - " + gAreaDB.getAreaFullName(chunk->getAreaID());
                                }

                                // _texture_effect_ids[effect_id]++;
                            }
                        }
                    }
                }
            }
        }

        void GroundEffectsTool::loadProjectSetRegistry()
        {
            _project_set_ids.clear();

            QFile file(QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath + "/ground_effect_sets.json"));
            if (!file.open(QIODevice::ReadOnly))
            {
                return;
            }

            QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
            for (auto const& value : doc.object()["sets"].toArray())
            {
                unsigned int const id = static_cast<unsigned int>(value.toInt());
                if (id)
                {
                    _project_set_ids.push_back(id);
                }
            }
        }

        void GroundEffectsTool::saveProjectSetRegistry()
        {
            QJsonArray sets;
            for (unsigned int id : _project_set_ids)
            {
                sets.append(static_cast<int>(id));
            }
            QJsonObject root;
            root["sets"] = sets;

            QFile file(QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath + "/ground_effect_sets.json"));
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            {
                file.write(QJsonDocument(root).toJson());
            }
            else
            {
                LogError << "Couldn't write the ground effect set registry to the project folder." << std::endl;
            }
        }

        void GroundEffectsTool::mergeProjectSetsIntoLoaded()
        {
            std::unordered_set<unsigned int> known_ids;
            known_ids.reserve(_loaded_effects.size());
            for (auto const& effect : _loaded_effects)
            {
                known_ids.insert(effect.ID);
            }

            for (unsigned int id : _project_set_ids)
            {
                if (known_ids.contains(id))
                {
                    continue;
                }

                ground_effect_set set;
                set.load_from_id(id);
                if (set.empty()) // record no longer in the dbc
                {
                    continue;
                }
                set.Name += " [saved]";
                _loaded_effects.push_back(set);
                known_ids.insert(id);
            }
        }

        void GroundEffectsTool::updateSetsList()
        {
            // project-saved sets stay listed whether or not a scanned chunk uses them
            mergeProjectSetsIntoLoaded();

            _effect_sets_list->clear();
            genEffectColors();

            int count = 0;
            for (auto& effect_set : _loaded_effects)
            {
                // We already check for id validity earlier
                unsigned int tex_ge_id = effect_set.ID;
                QColor color = QColor::fromRgbF(_effects_colors[count].r, _effects_colors[count].g, _effects_colors[count].b);
                QListWidgetItem* list_item = new QListWidgetItem(effect_set.Name.c_str());
                _effect_sets_list->addItem(list_item);
                list_item->setBackgroundColor(color);
                QPixmap pixmap(_effect_sets_list->iconSize());
                pixmap.fill(color);
                QIcon icon(pixmap);
                list_item->setIcon(icon);
                count++;
            }

            auto first_item = _effect_sets_list->itemAt(0, 0);
            if (_effect_sets_list->count() && first_item)
            {
                _effect_sets_list->setCurrentItem(first_item);
                auto effect = getSelectedGroundEffect();
                if (!effect.has_value())
                {
                    return;
                }
                setActiveGroundEffect(effect.value());
            }
        }

        void GroundEffectsTool::genEffectColors()
        {
            _effects_colors.clear();

            int color_count = 1;
            for (auto& effect : _loaded_effects)
            {
                // Same formula as in the shader.
                float partr, partg, partb;
                // TODO : Can use id instead of count?
                float r = modf(sin(glm::dot(glm::vec2(color_count), glm::vec2(12.9898, 78.233))) * 43758.5453, &partr);
                float g = modf(sin(glm::dot(glm::vec2(color_count), glm::vec2(11.5591, 70.233))) * 43569.5451, &partg);
                float b = modf(sin(glm::dot(glm::vec2(color_count), glm::vec2(13.1234, 76.234))) * 43765.5452, &partb);
                color_count++;
                _effects_colors.push_back(glm::vec3(r, g, b));
            }

            std::string active_texture = _texturing_tool->_current_texture->filename();
            // Check in loop instead to clear data everytime.
            if (active_texture.empty() || active_texture == "tileset\\generic\\black.blp")
            {
                return;
            } 

            for (MapTile* tile : _map_view->getWorld()->mapIndex.loaded_tiles())
            {
                tile->renderer()->setActiveRenderGEffectTexture(active_texture);
                for (int x = 0; x < 16; x++)
                {
                    for (int y = 0; y < 16; y++)
                    {
                        refreshChunkOverlayColor(tile, tile->getChunk(x, y));
                    }
                }
            }
        }

        void GroundEffectsTool::refreshChunkOverlayColor(MapTile* tile, MapChunk* chunk)
        {
            int chunk_index = chunk->px * 16 + chunk->py;

            // reset to black by default
            tile->renderer()->setChunkGroundEffectColor(chunk_index, glm::vec3(0.0, 0.0, 0.0));

            // ! Set the chunk active layer data.
            // new system : just update the active texture and mark dirty to the renderer
            // tile->renderer()->setChunkGroundEffectActiveData(chunk);

            std::string active_texture = _texturing_tool->_current_texture->filename();
            if (active_texture.empty() || active_texture == "tileset\\generic\\black.blp" || _loaded_effects.empty())
                return;

            for (int layer_id = 0; layer_id < chunk->getTextureSet()->num(); layer_id++)
            {
                auto texture_name = chunk->getTextureSet()->filename(layer_id);

                if (texture_name == active_texture)
                {
                    unsigned int const effect_id = chunk->getTextureSet()->getEffectForLayer(layer_id);

                    if (effect_id && !(effect_id == 0xFFFFFFFF))
                    {
                        ground_effect_set ground_effect;

                        if (_ground_effect_cache.contains(effect_id)) {
                            ground_effect = _ground_effect_cache.at(effect_id);
                        }
                        else {
                            ground_effect.load_from_id(effect_id);
                            _ground_effect_cache[effect_id] = ground_effect;
                        }

                        int count = -1;
                        bool found_debug = false;
                        for (auto& effect_set : _loaded_effects)
                        {
                            count++;
                            if (effect_id == effect_set.ID)
                            {
                                tile->renderer()->setChunkGroundEffectColor(chunk_index, _effects_colors[count]);
                                found_debug = true;
                                break;
                            }
                            if (_chkbox_merge_duplicates->isChecked() && (ground_effect == &effect_set)) // do deep comparison, find those that have the same effect as loaded effects, but diff id.
                            {
                                if (ground_effect.empty())
                                    continue;
                                // same color
                                tile->renderer()->setChunkGroundEffectColor(chunk_index, _effects_colors[count]);
                                found_debug = true;
                                break;
                            }
                        }
                        // in case some chunks couldn't be resolved, paint them in pure red
                        if (!found_debug)
                            tile->renderer()->setChunkGroundEffectColor(chunk_index, glm::vec3(1.0, 0.0, 0.0));
                    }
                    break;
                }
            }
        }

        void GroundEffectsTool::refreshOverlayForChunksInRange(glm::vec3 const& pos, float radius)
        {
            if (_cellBrush) return;
            _map_view->getWorld()->for_all_chunks_in_range(pos, radius
                , [&](MapChunk* chunk)
                {
                    refreshChunkOverlayColor(chunk->mt, chunk);
                    return false;
                });
        }

        void GroundEffectsTool::TextureChanged()
        {
            if (_cellBrush) return; // the sampled source is independent of the texture palette
            // TODO : Maybe load saved sets for the new texture.
            _loaded_effects.clear();
            _ground_effect_cache.clear();
            updateSetsList();

            _spinbox_doodads_amount->setValue(8);
            _cbbox_terrain_type->setCurrentIndex(0);

            for (int i = 0; i < 4; i++)
            {
                _weight_spinboxes[i]->setValue(1);
                updateDoodadPreviewRender(i);
            }

            updateWeightShares();
        }

        bool GroundEffectsTool::render_active_sets_overlay() const
        {
          return !_cellBrush && isVisible() && !render_exclusion_map_overlay() && _render_active_sets->isChecked() && render_mode();
        }

        bool GroundEffectsTool::render_placement_map_overlay() const
        {
          return !_cellBrush && isVisible() && !render_exclusion_map_overlay() && _render_placement_map->isChecked() && render_mode();
        }

        bool GroundEffectsTool::render_exclusion_map_overlay() const
        {
          return isVisible() && (_cellBrush ? _cellBrush->mask->isChecked() : brush_mode() == ground_effect_brush_mode::exclusion);
        }

        void GroundEffectsTool::change_radius(float change)
        {
          _effect_radius_slider->setValue(static_cast<float>(_effect_radius_slider->value()) + change);
        }


        //Close event triggers, hide event.
        void GroundEffectsTool::hideEvent(QHideEvent* event)
        {
          if (_cellBrush)
          {
            cancelGrassPick();
            clearCellPreview();
            finishCellStroke();
            emit cellBrushVisible(false);
          }
          if (_map_view->_world)
          {
            _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffectid_overlay = false;
            _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_groundeffect_layerid_overlay = false;
            _map_view->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_noeffectdoodad_overlay = false;
            _map_view->getWorld()->renderer()->markTerrainParamsUniformBlockDirty();
          }

          QWidget::hideEvent(event);
        }

        void GroundEffectsTool::setDoodadSlotFromBrowser(QString doodad_path)
        {
            if (_cellBrush) return;
            // the dbc stores a bare filename that the client resolves under
            // world/nodxt/detail/ (hardcoded prefix) - a model anywhere else
            // could never render, in noggit or in game
            QString normalized = doodad_path;
            normalized.replace('\\', '/');
            if (!normalized.startsWith("world/nodxt/detail/", Qt::CaseInsensitive))
            {
                QMessageBox::warning(this, QObject::tr("Ground Effect Doodad")
                    , "Detail doodads must be models under world\\nodxt\\detail\\.\nThe client resolves the dbc filename relative to that folder, so this model would never render.");
                return;
            }

            const QFileInfo info(doodad_path);
            const QString filename(info.fileName());

            if (_object_list->currentItem())
                _object_list->currentItem()->setText(filename);

            updateDoodadPreviewRender(_object_list->currentRow());
            updateWeightShares();
        }

        void GroundEffectsTool::updateDoodadPreviewRender(int slot_index)
        {
            QListWidgetItem* list_item = _object_list->item(slot_index);
            if (!list_item) // item(-1) when nothing is selected
            {
                return;
            }

            QString filename = list_item->text();

            if (filename.isEmpty() || filename == STRING_EMPTY_DISPLAY)
            {
                list_item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::plus));
            }
            else
            {
                // Load preview render. A few stock records reference models that
                // no longer ship (dead Tirisfal/Silverpine/Arathi entries) - a
                // failed render must not abort filling the other slots
                bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
                    == BlizzardArchive::ClientVersion::RETAIL;
                QString filepath = filename;
                try
                {
                    filepath = QString::fromStdString((retail ? Noggit::DetailDoodads::modelReference(filename.toStdString(), true) : "world/nodxt/detail/" + filename.toStdString()));
                    _preview_renderer->setModelOffscreen(filepath.toStdString());
                    list_item->setIcon(*_preview_renderer->renderToPixmap());
                    list_item->setToolTip(filepath);
                }
                catch (...)
                {
                    list_item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::exclamationtriangle));
                    list_item->setToolTip(filepath + " (preview render failed)");
                    LogError << "Ground effect doodad preview render failed for "
                        << filepath.toStdString() << std::endl;
                }
            }
        }

        GroundEffectsTool::~GroundEffectsTool()
        {
            unload();
        }

        void GroundEffectsTool::unload()
        {
          if (!_preview_renderer)
          {
            return;
          }

          _preview_renderer->unloadOpenglData();
          delete _preview_renderer;
          _preview_renderer = nullptr;
        }

        float GroundEffectsTool::radius() const
        {
          return _effect_radius_slider->value();
        }

        ground_effect_brush_mode GroundEffectsTool::brush_mode() const
        {
            if (_cellBrush && _cellBrush->restore->isChecked())
                return ground_effect_brush_mode::restore;
            if (!_cellBrush && !_brush_grup_box->isChecked())
            {
                return ground_effect_brush_mode::none;
            }
            else if (_paint_effect->isChecked())
            {
                return ground_effect_brush_mode::effect;
            }
            else if (_paint_exclusion->isChecked())
            {
                return ground_effect_brush_mode::exclusion;
            }
            return ground_effect_brush_mode::none;
        }

        bool GroundEffectsTool::render_mode() const
        {
          return _cellBrush ? (_cellBrush->grid->isChecked() || _cellBrush->mask->isChecked()) : _render_group_box->isChecked();
        }

        void GroundEffectsTool::delete_renderer()
        {
          // unload() nulls the pointer so the destructor doesn't free it twice
          unload();
        }

        void GroundEffectsTool::showEvent(QShowEvent* event)
        {
          QWidget::showEvent(event);
          if (_cellBrush)
          {
            QSignalBlocker const guard(_cellBrush->details);
            _cellBrush->details->setChecked(_map_view->getWorld()->renderer()->_draw_detail_doodads);
            emit cellBrushVisible(true);
          }
          updateTerrainUniformParams();
        }

        std::optional<ground_effect_set> GroundEffectsTool::getSelectedGroundEffect()
        {
            if (_cellBrush) return std::nullopt;
            int index = _effect_sets_list->currentIndex().row();
            if (_loaded_effects.empty() || !_effect_sets_list->count() || index == -1)
            {
                return std::nullopt;
            }
            auto effect = _loaded_effects[index];
            return effect;
        }

        std::optional<glm::vec3> GroundEffectsTool::getSelectedEffectColor()
        {
            int index = _effect_sets_list->currentIndex().row();
            if (_loaded_effects.empty() || !_effect_sets_list->count() || index == -1)
            {
                return std::nullopt;
            }
            glm::vec3 effect_color = _effects_colors[index];
            return effect_color;
        }

        namespace
        {
            // shared tail of every disk-sweep confirmation prompt
            constexpr char const* STRING_DISK_SWEEP_WARNING = "Affected ADTs are written to disk immediately and this cannot be undone.";

            QString normalizedDoodadFilename(QString name)
            {
                name = name.toLower();
                name.replace(".mdx", ".m2");
                name.replace(".mdl", ".m2");
                return name;
            }

            // Returns the id of the GroundEffectDoodad record for this filename,
            // creating the record if no existing one matches.
            unsigned int findOrCreateGroundEffectDoodad(std::string const& filename)
            {
                QString const wanted = normalizedDoodadFilename(QString(filename.c_str()));

                for (auto it = gGroundEffectDoodadDB.begin(); it != gGroundEffectDoodadDB.end(); ++it)
                {
                    if (normalizedDoodadFilename(QString(it->getString(GroundEffectDoodadDB::Filename))) == wanted)
                    {
                        return it->getUInt(GroundEffectDoodadDB::ID);
                    }
                }

                int const new_id = gGroundEffectDoodadDB.getEmptyRecordID();
                auto record = gGroundEffectDoodadDB.addRecord(new_id);
                record.writeString(GroundEffectDoodadDB::Filename, filename);
                return static_cast<unsigned int>(new_id);
            }
        }

        void GroundEffectsTool::createNewSet()
        {
            ground_effect_set new_set;
            new_set.Name = "New Set (unsaved)";
            new_set.Amount = 8;
            _loaded_effects.push_back(new_set);
            updateSetsList();
            _effect_sets_list->setCurrentRow(_effect_sets_list->count() - 1);
        }

        void GroundEffectsTool::duplicateSelectedSet()
        {
            int const index = _effect_sets_list->currentIndex().row();
            if (_loaded_effects.empty() || index < 0 || index >= static_cast<int>(_loaded_effects.size()))
            {
                QMessageBox::information(this, QObject::tr("Duplicate Ground Effect Set"), QObject::tr("Select a set to duplicate first."));
                return;
            }

            ground_effect_set copy = _loaded_effects[index];
            copy.Name = (copy.ID ? std::to_string(copy.ID) : copy.Name) + " copy (unsaved)";
            copy.ID = 0;
            _loaded_effects.push_back(copy);
            updateSetsList();
            _effect_sets_list->setCurrentRow(_effect_sets_list->count() - 1);
        }

        void GroundEffectsTool::deleteSelectedSet()
        {
            int const index = _effect_sets_list->currentIndex().row();
            if (_loaded_effects.empty() || index < 0 || index >= static_cast<int>(_loaded_effects.size()))
            {
                QMessageBox::information(this, QObject::tr("Delete Ground Effect Set"), QObject::tr("Select a set to delete first."));
                return;
            }

            ground_effect_set const& set = _loaded_effects[index];

            if (set.ID)
            {
                if (QMessageBox::question(this
                    , QObject::tr("Delete Ground Effect Set")
                    , QString("Delete GroundEffectTexture record %1 from the dbc?\nEvery map using this id loses its effect (chunks referencing it spawn nothing).\nThis cannot be undone.").arg(set.ID)
                    , QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
                {
                    return;
                }

                gGroundEffectTextureDB.removeRecord(set.ID);
                if (!Noggit::ClientData::saveEditorDatabase(gGroundEffectTextureDB, this)) return;

                // cached per-chunk placements rebuild without the record
                DetailDoodads::bumpDbcStamp();

                // the overlay must stop resolving the deleted id
                _ground_effect_cache.erase(set.ID);

                auto it = std::find(_project_set_ids.begin(), _project_set_ids.end(), set.ID);
                if (it != _project_set_ids.end())
                {
                    _project_set_ids.erase(it);
                    saveProjectSetRegistry();
                }

                // the shared GroundEffectDoodad records stay: other sets may use them
            }

            _loaded_effects.erase(_loaded_effects.begin() + index);
            updateSetsList();
        }

        void GroundEffectsTool::updateWeightShares()
        {
            // spinbox valueChanged fires during construction, before the labels exist
            if (!_weight_share_labels[3])
            {
                return;
            }

            // replicates the client's stride-13, 16-slot spawn table build (see
            // DetailDoodads.cpp): later writes win, the padding cycles all id
            // slots including empty ones
            int spawn_table[16];
            std::fill(spawn_table, spawn_table + 16, -1);

            int write_pos = 0;
            int total = 0;
            for (int k = 0; k < 4; ++k)
            {
                int weight = static_cast<int>(_weight_spinboxes[k]->value());
                if (weight <= 0)
                {
                    continue;
                }
                total += weight;
                while (weight--)
                {
                    spawn_table[write_pos & 15] = k;
                    write_pos += 13;
                }
            }
            while (total < 16)
            {
                spawn_table[write_pos & 15] = total & 3;
                ++total;
                write_pos += 13;
            }

            int counts[4] = { 0, 0, 0, 0 };
            for (int s = 0; s < 16; ++s)
            {
                if (spawn_table[s] >= 0)
                {
                    counts[spawn_table[s]]++;
                }
            }

            for (int k = 0; k < 4; ++k)
            {
                QListWidgetItem* item = _object_list->item(k);
                bool const has_doodad = item && !item->text().isEmpty() && item->text() != STRING_EMPTY_DISPLAY;
                int const percent = counts[k] * 100 / 16;

                if (!counts[k])
                {
                    _weight_share_labels[k]->setText("0%");
                }
                else if (has_doodad)
                {
                    _weight_share_labels[k]->setText(QString::number(percent) + "%");
                }
                else
                {
                    // table entries pointing at an empty slot spawn nothing
                    _weight_share_labels[k]->setText(QString::number(percent) + "% empty");
                }
            }
        }

        void GroundEffectsTool::saveSelectedSet()
        {
            int const index = _effect_sets_list->currentIndex().row();
            if (_loaded_effects.empty() || index < 0 || index >= static_cast<int>(_loaded_effects.size()))
            {
                QMessageBox::information(this, QObject::tr("Save Ground Effect Set"), QObject::tr("Select or create a set first."));
                return;
            }

            std::string filenames[4];
            bool any_doodad = false;
            for (int i = 0; i < 4; ++i)
            {
                QString const text = _object_list->item(i)->text();
                if (text.isEmpty() || text == STRING_EMPTY_DISPLAY)
                {
                    continue;
                }
                filenames[i] = text.toStdString();
                any_doodad = true;
            }

            if (!any_doodad)
            {
                QMessageBox::information(this, QObject::tr("Save Ground Effect Set"), QObject::tr("The set needs at least one doodad."));
                return;
            }

            ground_effect_set& set = _loaded_effects[index];

            QDialog save_dialog(this);
            save_dialog.setWindowFlags(Qt::Dialog | Qt::WindowCloseButtonHint);
            save_dialog.setWindowTitle(QObject::tr("Save Ground Effect Set"));
            auto dialog_layout = new QVBoxLayout(&save_dialog);
            dialog_layout->addWidget(new QLabel(QObject::tr("GroundEffectTexture Id : "), &save_dialog));
            auto id_spinbox = new QSpinBox(&save_dialog);
            id_spinbox->setRange(1, std::numeric_limits<int>::max());
            id_spinbox->setValue(set.ID ? static_cast<int>(set.ID) : gGroundEffectTextureDB.getEmptyRecordID());
            dialog_layout->addWidget(id_spinbox);
            dialog_layout->addWidget(new QLabel(QObject::tr("Saving to an id that already exists overwrites that record\nfor every map using it."), &save_dialog));
            auto save_button = new QPushButton(QObject::tr("Save"), &save_dialog);
            dialog_layout->addWidget(save_button);
            connect(save_button, &QPushButton::clicked, &save_dialog, &QDialog::accept);

            if (save_dialog.exec() != QDialog::Accepted)
            {
                return;
            }

            unsigned int const record_id = static_cast<unsigned int>(id_spinbox->value());

            unsigned int doodad_ids[4] = { 0, 0, 0, 0 };
            for (int i = 0; i < 4; ++i)
            {
                if (!filenames[i].empty())
                {
                    doodad_ids[i] = findOrCreateGroundEffectDoodad(filenames[i]);
                }
            }

            DBCFile::Record record = gGroundEffectTextureDB.CheckIfIdExists(record_id)
                ? gGroundEffectTextureDB.getByID(record_id)
                : gGroundEffectTextureDB.addRecord(record_id);

            for (int i = 0; i < 4; ++i)
            {
                record.write(GroundEffectTextureDB::Doodads + i, doodad_ids[i]);
                record.write(GroundEffectTextureDB::Weights + i, static_cast<unsigned int>(_weight_spinboxes[i]->value()));
            }
            record.write(GroundEffectTextureDB::Amount, static_cast<unsigned int>(_spinbox_doodads_amount->value()));
            record.write(GroundEffectTextureDB::TerrainType, _cbbox_terrain_type->currentData().toUInt());

            if (!Noggit::ClientData::saveEditorDatabase(gGroundEffectDoodadDB, this)) return;
            if (!Noggit::ClientData::saveEditorDatabase(gGroundEffectTextureDB, this)) return;

            // cached per-chunk placements rebuild against the new records
            DetailDoodads::bumpDbcStamp();

            if (std::find(_project_set_ids.begin(), _project_set_ids.end(), record_id) == _project_set_ids.end())
            {
                _project_set_ids.push_back(record_id);
                saveProjectSetRegistry();
            }

            set.ID = record_id;
            set.Amount = _spinbox_doodads_amount->value();
            set.TerrainType = _cbbox_terrain_type->currentData().toUInt();
            for (int i = 0; i < 4; ++i)
            {
                set.Doodads[i].ID = doodad_ids[i];
                set.Doodads[i].filename = filenames[i];
                set.Weights[i] = _weight_spinboxes[i]->value();
            }
            set.rebuild_name();

            _ground_effect_cache[record_id] = set;

            updateSetsList();
            _effect_sets_list->setCurrentRow(index);
        }

        void GroundEffectsTool::applySelectedSet()
        {
            auto effect = getSelectedGroundEffect();
            if (!effect.has_value() || !effect->ID)
            {
                QMessageBox::information(this, QObject::tr("Apply Ground Effect"), QObject::tr("Select a saved set first (unsaved sets have no id to apply)."));
                return;
            }

            std::string const texture = _texturing_tool->_current_texture->filename();
            if (texture.empty() || texture == STRING_EMPTY_TEXTURE)
            {
                QMessageBox::information(this, QObject::tr("Apply Ground Effect"), QObject::tr("Select a texture first."));
                return;
            }

            applyEffectIdAtScope(texture, effect->ID, _apply_override_cb->isChecked()
                , QString("Apply this effect to the texture on every ADT of the map?\n") + STRING_DISK_SWEEP_WARNING);
        }

        void GroundEffectsTool::clearEffectsAtScope()
        {
            bool const all_textures = _clear_all_textures_cb->isChecked();

            std::string texture;
            if (!all_textures)
            {
                texture = _texturing_tool->_current_texture->filename();
                if (texture.empty() || texture == STRING_EMPTY_TEXTURE)
                {
                    QMessageBox::information(this, QObject::tr("Clear Ground Effects"), QObject::tr("Select a texture first, or check \"All textures\"."));
                    return;
                }
            }

            applyEffectIdAtScope(texture, 0, true
                , all_textures
                  ? QString("Remove ALL ground effects from every ADT of the map?\n") + STRING_DISK_SWEEP_WARNING
                  : QString("Remove the texture's ground effect from every ADT of the map?\n") + STRING_DISK_SWEEP_WARNING);
        }

        void GroundEffectsTool::applyEffectIdAtScope(std::string const& texture, unsigned int effect_id, bool override_existing, QString const& global_confirm)
        {
            World* world = _map_view->getWorld();
            glm::vec3 const camera_pos = _map_view->getCamera()->position;

            switch (_generate_type_group->checkedId())
            {
            case 0: // current zone
            case 1: // current area
            {
                bool const whole_zone = _generate_type_group->checkedId() == 0;

                auto area_id = world->for_maybe_chunk_at(camera_pos, [](MapChunk* chunk) { return chunk->getAreaID(); });
                if (!area_id.has_value())
                {
                    QMessageBox::information(this, QObject::tr("Apply Ground Effect"), QObject::tr("The camera is not over a loaded tile."));
                    return;
                }

                int target_area = area_id.value();
                if (whole_zone)
                {
                    target_area = AreaDB::resolve_zone_id(target_area);
                }

                if (_scope_disk_sweep_cb->isChecked())
                {
                    QString const area_name(gAreaDB.getAreaFullName(target_area).c_str());
                    if (QMessageBox::question(this
                        , effect_id ? "Apply ground effect to area on disk" : "Clear ground effects from area on disk"
                        , QString("%1 \"%2\" (area %3) across every ADT of the map?\n%4")
                            .arg(effect_id ? "Apply the effect to" : "Clear ground effects from").arg(area_name).arg(target_area).arg(STRING_DISK_SWEEP_WARNING)
                        , QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
                    {
                        return;
                    }
                    world->applyGroundEffectGlobal(texture, effect_id, override_existing, target_area, whole_zone);
                }
                else
                {
                    NOGGIT_ACTION_MGR->beginAction(_map_view, Noggit::ActionFlags::eCHUNKS_LAYERINFO);
                    world->applyGroundEffectToArea(target_area, whole_zone, texture, effect_id, override_existing);
                    NOGGIT_ACTION_MGR->endAction();
                }
                break;
            }
            case 2: // current tile
            {
                NOGGIT_ACTION_MGR->beginAction(_map_view, Noggit::ActionFlags::eCHUNKS_LAYERINFO);
                world->applyGroundEffectToTileAt(camera_pos, texture, effect_id, override_existing);
                NOGGIT_ACTION_MGR->endAction();
                break;
            }
            case 3: // global
            {
                if (QMessageBox::question(this
                    , effect_id ? "Apply ground effect globally" : "Clear ground effects globally"
                    , global_confirm
                    , QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
                {
                    return;
                }
                world->applyGroundEffectGlobal(texture, effect_id, override_existing);
                break;
            }
            default:
                return;
            }

            genEffectColors();
        }

        void GroundEffectsTool::setActiveGroundEffect(ground_effect_set const& effect)
        {
            // Sets a ground effect to be actively selected in the UI.
            _spinbox_doodads_amount->setValue(effect.Amount);
            int const terrain_type_index = _cbbox_terrain_type->findData(QVariant(effect.TerrainType));
            _cbbox_terrain_type->setCurrentIndex(terrain_type_index >= 0 ? terrain_type_index : 0);

            for (int i = 0; i < 4; ++i)
            {
                _weight_spinboxes[i]->setValue(effect.Weights[i]);
                QString filename(effect.Doodads[i].filename.c_str());
                // Replace old extensions in the DBC.
                filename = filename.replace(".mdx", ".m2", Qt::CaseInsensitive);
                filename = filename.replace(".mdl", ".m2", Qt::CaseInsensitive);

                // TODO turn this into an array of elements.
                if (filename.isEmpty())
                {
                    _object_list->item(i)->setText(STRING_EMPTY_DISPLAY);
                }

                else
                {
                    _object_list->item(i)->setText(filename);
                }
                updateDoodadPreviewRender(i);
            }

            updateWeightShares();
        }

        void ground_effect_set::load_from_id(unsigned int effect_id)
        {
            if (!effect_id || (effect_id == 0xFFFFFFFF))
            {
                return;
            }
                
            if (!gGroundEffectTextureDB.CheckIfIdExists(effect_id))
            {
                return;
            }

            try
            {
                DBCFile::Record GErecord = gGroundEffectTextureDB.getByID(effect_id);
                ID = GErecord.getUInt(GroundEffectTextureDB::ID);
                Amount = GErecord.getUInt(GroundEffectTextureDB::Amount);
                TerrainType = GErecord.getUInt(GroundEffectTextureDB::TerrainType);

                for (int i = 0; i < 4; ++i)
                {
                    Weights[i] = GErecord.getUInt(GroundEffectTextureDB::Weights + i);
                    unsigned const curDoodadId
                    { 
                        GErecord.getUInt(GroundEffectTextureDB::Doodads + i) 
                    };

                    if (!curDoodadId)
                    {
                        continue;
                    }
                    
                    if (!gGroundEffectDoodadDB.CheckIfIdExists(curDoodadId))
                    {
                        continue;
                    }
                        
                    Doodads[i].ID = curDoodadId;
                    QString filename = gGroundEffectDoodadDB.getByID(curDoodadId).getString(GroundEffectDoodadDB::Filename);

                    filename.replace(".mdx", ".m2", Qt::CaseInsensitive);
                    filename.replace(".mdl", ".m2", Qt::CaseInsensitive);

                    Doodads[i].filename = filename.toStdString();
                }

                rebuild_name();
            }
            catch (GroundEffectTextureDB::NotFound)
            {
                ID = 0;
                LogError << "Couldn't find ground effect Id : " << effect_id << "in GroundEffectTexture.dbc" << std::endl;
            }
        }

        void ground_effect_set::rebuild_name()
        {
            std::string doodad_names;
            int doodad_count = 0;
            for (int i = 0; i < 4; ++i)
            {
                if (Doodads[i].filename.empty())
                {
                    continue;
                }
                doodad_count++;
                if (doodad_count <= 2)
                {
                    std::string stem = Doodads[i].filename;
                    size_t const dot = stem.find_last_of('.');
                    if (dot != std::string::npos)
                    {
                        stem.resize(dot);
                    }
                    if (!doodad_names.empty())
                    {
                        doodad_names += ", ";
                    }
                    doodad_names += stem;
                }
            }

            Name = std::to_string(ID);
            if (doodad_count)
            {
                Name += " - " + doodad_names;
                if (doodad_count > 2)
                {
                    Name += " +" + std::to_string(doodad_count - 2);
                }
            }
            else
            {
                Name += " - no doodads";
            }
        }

        bool ground_effect_set::empty() const
        {
          return !ID;
        }

        bool ground_effect_set::operator== (ground_effect_set* effect2)
        {
          return (TerrainType == effect2->TerrainType && Amount == effect2->Amount
            && Doodads[0] == &effect2->Doodads[0] && Doodads[1] == &effect2->Doodads[1]
            && Doodads[2] == &effect2->Doodads[2] && Doodads[3] == &effect2->Doodads[3]
            && Weights[0] == effect2->Weights[0] && Weights[1] == effect2->Weights[1]
            && Weights[2] == effect2->Weights[2] && Weights[3] == effect2->Weights[3]
            );
        }

        bool ground_effect_doodad::empty() const
        {
          return filename.empty();
        }

        bool ground_effect_doodad::operator== (ground_effect_doodad* doodad2)
        {
          return filename == doodad2->filename;
        }
}
}
