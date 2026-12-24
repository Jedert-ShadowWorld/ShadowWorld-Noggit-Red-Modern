// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LightEditor.hpp"
#include <noggit/application/Configuration/NoggitApplicationConfiguration.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/DBC.h>
#include <noggit/MapView.h>
#include <noggit/Model.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/ui/FontAwesome.hpp>
#include <noggit/ui/widgets/LightViewWidget.h>
#include <noggit/World.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <format>
#include <map>
#include <string>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDial>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStringList>
#include <QTabWidget>
#include <QTextStream>
#include <QTreeWidget>


using namespace Noggit::Ui::Tools;

namespace
{
	// The dock scrolls the active form. Qt otherwise sizes both tabs to the taller page.
	class AtmosphereTabPage final : public QWidget
	{
	public:
		using QWidget::QWidget;
		QSize sizeHint() const override { return isHidden() ? QSize(0, 0) : QWidget::sizeHint(); }
		QSize minimumSizeHint() const override { return isHidden() ? QSize(0, 0) : QWidget::minimumSizeHint(); }
	};

	constexpr auto LightIdRole = Qt::UserRole + 1;

	int selectedLightListId(QListWidget const* list)
	{
		for (auto const* item : list->selectedItems())
			if (!item->isHidden()) return item->data(LightIdRole).toInt();
		return 0;
	}

	QListWidgetItem* findLightListItem(QListWidget const* list, int id)
	{
		if (!id) return nullptr;
		for (int i = 0; i < list->count(); ++i)
			if (list->item(i)->data(LightIdRole).toInt() == id) return list->item(i);
		return nullptr;
	}

	void selectLightListItem(QListWidget* list, int id, bool scrollToItem)
	{
		QSignalBlocker const blocker(list);
		auto* item = findLightListItem(list, id);
		if (item && !item->isHidden())
		{
			list->setCurrentItem(item, QItemSelectionModel::ClearAndSelect);
			if (scrollToItem) list->scrollToItem(item);
		}
		else
		{
			list->clearSelection();
			list->setCurrentItem(nullptr);
		}
	}
}

LightEditor::LightEditor(MapView* map_view, QWidget* parent)
: QWidget(parent)
, _map_view(map_view)
, _world(map_view->getWorld())
, _retail(Noggit::Project::CurrentProject::get()->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
{
	setMinimumWidth(250);
	// setMaximumWidth(250);

	auto layout = new QVBoxLayout(this);
	layout->setAlignment(Qt::AlignTop);

	lightning_tabs = new QTabWidget(this);
	layout->addWidget(lightning_tabs);

	// light select tab
	auto makePage = [this]() -> QWidget* {
		return _retail ? new AtmosphereTabPage(lightning_tabs) : new QWidget(lightning_tabs);
	};
	auto light_selection_widget = makePage();
	auto light_selection_layout = new QVBoxLayout(light_selection_widget);
	light_selection_layout->setContentsMargins(0, 0, 0, 0);
	if (_retail) light_selection_layout->setAlignment(Qt::AlignTop);
	lightning_tabs->addTab(light_selection_widget, QObject::tr("Light Selection"));

	// light edit tab
	_light_editing_widget = makePage();
	_light_editing_widget->setEnabled(false);
	auto light_editing_layout = new QVBoxLayout(_light_editing_widget);
	light_editing_layout->setContentsMargins(0, 0, 0, 0);
	if (_retail) light_editing_layout->setAlignment(Qt::AlignTop);
	lightning_tabs->addTab(_light_editing_widget, QObject::tr("Edit Light"));
	if (_retail)
	{
		lightning_tabs->setTabEnabled(1, false);
		setupRetailLightingSources(layout);
	}

	QPushButton* lightningInfoDialogButton = new QPushButton(tr("View Lighting Info"), this);
	lightningInfoDialogButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::sun));
	light_selection_layout->addWidget(lightningInfoDialogButton);

	_lightning_info_dialog = new LightningInfoDialog(this, this);

	// TODO can save this as a nice reusable text+tooltip indicator label widget
	QLabel* active_lights_label = new QLabel(QObject::tr("Active Lights :"), this);
	// Create a separate label for the icon
	QLabel* active_lights_icon_label = new QLabel(this);
	QIcon infoIcon = QApplication::style()->standardIcon(QStyle::SP_MessageBoxInformation);
	QPixmap infoPixmap = infoIcon.pixmap(16, 16);
	active_lights_icon_label->setPixmap(infoPixmap);
	// Set the tooltip text
	active_lights_icon_label->setToolTip("Current active Lights at camera position."
												"\nThe global light is used when no other light is active, or blended with them when not within inner radius."
												+ (_retail ? tr("\nClick a row to edit it.") : tr("\nDouble-click a row to edit it.")));
	// Add both labels to a horizontal layout
	QHBoxLayout* active_ligths_label_layout = new QHBoxLayout;
	// active_ligths_label_layout->setContentsMargins(0, 0, 0, 0);
	active_ligths_label_layout->addWidget(active_lights_icon_label);
	active_ligths_label_layout->addWidget(active_lights_label);
	active_ligths_label_layout->addStretch();

	light_selection_layout->addLayout(active_ligths_label_layout);

	// current active lights tree
	_active_lights_tree = new QListWidget(this);
	light_selection_layout->addWidget(_active_lights_tree);
	// _light_tree->setWindowTitle("Current map lights");
	_active_lights_tree->setViewMode(QListView::ListMode);
	_active_lights_tree->setSelectionMode(QAbstractItemView::SingleSelection);
	_active_lights_tree->setSelectionBehavior(QAbstractItemView::SelectItems);
	_active_lights_tree->setFixedHeight(60);
	_active_lights_tree->setUniformItemSizes(true);
	// _active_lights_tree->setContextMenuPolicy(Qt::CustomContextMenu);

	// QPushButton* GetCurrentSkyButton = new QPushButton("Edit current position's light", this);
	// GetCurrentSkyButton->setToolTip("Selection the highest weight light at camera's position");
	// GetCurrentSkyButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::cog));
	// light_selection_layout->addWidget(GetCurrentSkyButton);

	// auto lightningBox = new ExpanderWidget(this);
	// auto lightningBox_content = new QWidget(this);
	// auto lightningBox_content_layout = new QFormLayout(lightningBox_content);
	// lightningBox_content_layout->setAlignment(Qt::AlignTop);
	// lightningBox->setExpanderTitle("Current Lightning");

// 	_highest_weight_sky_label = new QLabel("None/Not initialized", this);
// 	lightningBox_content_layout->addRow("Highest Weight Light", _highest_weight_sky_label);
// 
// 	// current colors preview
// 	for (int i = 0; i < NUM_SkyColorNames; ++i)
// 	{
// 		std::string color_name = sky_color_names_map.at(i);
// 
// 		_current_lightning_colors_labels[i] = new QLabel(this);
// 		QLabel* colorIconLabel = _current_lightning_colors_labels[i];
// 		QPixmap colorIcon(16, 16);  // Create a 16x16 px pixmap
// 		colorIcon.fill(Qt::transparent);  // Transparent background
// 
// 		// Use QPainter to draw a red square icon
// 		QPainter painter(&colorIcon);
// 		painter.setBrush(QBrush(Qt::black));  // Set the brush to red
// 		painter.setPen(Qt::NoPen);  // No border
// 		painter.drawRect(0, 0, 16, 16);  // Draw the square
// 		colorIconLabel->setPixmap(colorIcon);  // Set the pixmap
// 
// 		lightningBox_content_layout->addRow(color_name.c_str(), colorIconLabel);
// 	}
// 	// current float params preview
// 	for (int i = 0; i < NUM_SkyFloatParamsNames; ++i)
// 	{
// 		_current_lightning_floats_labels[i] = new QLabel("0", this);
// 
// 		lightningBox_content_layout->addRow(sky_float_values_names_map.at(i).c_str(), _current_lightning_floats_labels[i]);
// 	}
// 	// light params preview
// 	{
// 		_river_shallow_alpha_label_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Shallow Water Alpha", _river_shallow_alpha_label_label);
// 		_river_deep_alpha_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Deep Water Alpha", _river_deep_alpha_label);
// 		_ocean_shallow_alpha_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Shallow Ocean Alpha", _ocean_shallow_alpha_label);
// 		_ocean_deep_alpha_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Deep Water Alpha", _ocean_deep_alpha_label);
// 		_glow_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Glow", _glow_label);
// 		_highlight_label = new QLabel("0", this);
// 		lightningBox_content_layout->addRow("Highlight Sky", _highlight_label);
// 	}

	// lightningBox->addPage(lightningBox_content);
	// light_selection_layout->addWidget(lightningBox);

	if (_retail)
	{
		_atmosphere_scope = new QComboBox(this);
		_atmosphere_scope->addItems({tr("Nearby atmospheres"), tr("All map atmospheres")});
		light_selection_layout->addWidget(_atmosphere_scope);
	}
	else light_selection_layout->addWidget(new QLabel(QObject::tr("Current Map Lights :"), this));


	QHBoxLayout* filter_tree_ledit_layout = new QHBoxLayout;
	filter_tree_ledit_layout->addWidget(new QLabel(QObject::tr("Filter :"), this));
	_light_tree_filter = new QLineEdit(this);
	filter_tree_ledit_layout->addWidget(_light_tree_filter);
	// filter_tree_ledit_layout->addStretch();
	light_selection_layout->addLayout(filter_tree_ledit_layout);

	_light_tree = new QListWidget(this);
	light_selection_layout->addWidget(_light_tree);
	// _light_tree->setWindowTitle("Current map lights");
	_light_tree->setViewMode(QListView::ListMode);
	_light_tree->setSelectionMode(QAbstractItemView::SingleSelection);
	_light_tree->setSelectionBehavior(QAbstractItemView::SelectItems);
	_light_tree->setFixedHeight(_retail ? 150 : 580);
	_light_tree->setUniformItemSizes(true);


	// load name definitions from csv file
	std::string definitions_path = Noggit::Application::NoggitApplication::instance()->getConfiguration()->ApplicationNoggitDefinitionsPath
															 + "\\light_dbc_names.csv";
	QString qPath = QString::fromStdString(definitions_path);
	QFile file(qPath);

	bool found_definitions = false;
	// load light names definition from csv file.
	if (file.open(QIODevice::ReadOnly | QIODevice::Text)) 
	{
		found_definitions = true;

		QTextStream in(&file);

		// Skip the header line
		std::string headerLine = in.readLine().toStdString();
		assert(headerLine == "ID,Name"); // "ID,Name,mapid"

		while (!in.atEnd()) 
		{
			QString line = in.readLine();
			QStringList fields = line.split(',');

			// Ensure there are at least two fields (ID and Name)
			assert(fields.size() == 2);
			if (fields.size() < 2) {
				continue;
			}
			bool ok;
			/*
			int map_id = fields[2].toInt(&ok);
			// only load this map ?
			if (map_id != _world->getMapID())
				continue;
			*/

			int id = fields[0].toInt(&ok);
			assert(ok);
			std::string const map_name = fields[1].toStdString();

			if (map_name.empty())
				continue;

			light_names_map[id] = map_name;
		}
		file.close();
	}

	// Load Tree from dbc. Could potentially be done from _world->renderer()->skies()->skies but it needs to be loaded first
	if (!_retail) for (DBCFile::Iterator i = gLightDB.begin(); i != gLightDB.end(); ++i)
	{
		if (i->getInt(LightDB::Map) == _world->getMapID())
		{
			QListWidgetItem* item = new QListWidgetItem();

			std::stringstream ss;
			unsigned int light_id = i->getUInt(LightDB::ID);
			item->setData(Qt::UserRole + 1, QVariant(light_id) );

			bool global = (i->getFloat(LightDB::PositionX) == 0.0f && i->getFloat(LightDB::PositionY) == 0.0f
							&& i->getFloat(LightDB::PositionZ) == 0.0f);

			std::string light_name = getLightName(light_id, global); // TODO light zone arg

			if (global)
			{
				item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::sun));
			}

			ss << light_id << "-" << light_name;
			item->setText(QString(ss.str().c_str()));
			// if (global)
			_light_tree->addItem(item);

			if (global)
			{
				_light_tree->setCurrentItem(item);
			}
		}
	}

	QPushButton* GetSelectedSkyButton = new QPushButton(QObject::tr("Edit selected light"), this);
	GetSelectedSkyButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::cog));
	light_selection_layout->addWidget(GetSelectedSkyButton);

	QPushButton* addNewSkyButton = new QPushButton(_retail ? "Add Local Light at Camera" : "(IN DEV) Duplicate selected(create new)", this);
	addNewSkyButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::plus));
	light_selection_layout->addWidget(addNewSkyButton);

	QPushButton* deleteSkyButton = new QPushButton(_retail ? "Delete Selected Light" : "(IN DEV) delete light", this);
	deleteSkyButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::times));
	if (!_retail) light_selection_layout->addWidget(deleteSkyButton);
	if (_retail)
	{
		addNewSkyButton->setToolTip(QObject::tr("Use the selected light as a template. Without a selection, use the map's global light."));
		_delete_retail_light = deleteSkyButton;
		deleteSkyButton->setEnabled(false);
		for (auto* list : {_active_lights_tree, _light_tree})
			connect(list, &QListWidget::itemSelectionChanged, this, [this, list] {
				selectRetailLight(selectedLightListId(list));
			});
	}

	if (_retail)
	{
		connect(_atmosphere_scope, qOverload<int>(&QComboBox::currentIndexChanged), this,
			[this] { refreshAtmosphereList(true); });
		for (auto* list : {_active_lights_tree, _light_tree})
			connect(list, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
				if (auto* sky = _world->renderer()->skies()->findSkyById(item->data(LightIdRole).toInt()))
					loadSelectSky(sky);
			});
		auto* global = new QPushButton(tr("Edit global atmosphere"), this);
		light_selection_layout->addWidget(global);
		connect(global, &QPushButton::clicked, this, [this] {
			for (auto& sky : _world->renderer()->skies()->skies)
				if (sky.global) { loadSelectSky(&sky); break; }
		});
		auto* back = new QPushButton(tr("Back to all map atmospheres"), this);
		light_editing_layout->addWidget(back);
		connect(back, &QPushButton::clicked, this, [this] {
			_atmosphere_scope->setCurrentIndex(1);
			_light_tree_filter->clear();
			lightning_tabs->setCurrentIndex(0);
		});
		connect(lightning_tabs, &QTabWidget::currentChanged, this, [this](int tab) {
			lightning_tabs->updateGeometry();
			if (tab == 0) { clearAtmosphereSelection(); refreshAtmosphereList(true); }
		});
	}

	QPushButton* portToSkyButton = new QPushButton(QObject::tr("(IN DEV) port to light"), this);
	portToSkyButton->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::running));
	light_selection_layout->addWidget(portToSkyButton);
	portToSkyButton->setVisible(!_retail);

	light_selection_layout->addStretch();

	// global settings ********************************************************************************************** //
	// TODO : name lights on laoding instead
	light_editing_layout->addWidget(new QLabel(QObject::tr("Selected Light :"), this), 0);
	lightid_label = new QLabel(QObject::tr("No light selected"), this);
	light_editing_layout->addWidget(lightid_label);
	if (_retail)
	{
		_zone_light_vertex_label = new QLabel(this);
		_zone_light_vertex_label->hide();
		light_editing_layout->addWidget(_zone_light_vertex_label);
		light_editing_layout->addWidget(createLightPlacementControls(_light_editing_widget));
	}
	if (_retail)
	{
		_hold_atmosphere = new QCheckBox(tr("Hold atmosphere preview"), this);
		_hold_atmosphere->setToolTip(tr("Preview this profile across the scene until you return to browsing or clear this option."));
		light_editing_layout->addWidget(_hold_atmosphere);
		connect(_hold_atmosphere, &QCheckBox::toggled, this, [this](bool checked) {
			_world->renderer()->skies()->holdAtmosphere(checked ? _selected_sky_id : 0);
			updateLightning();
			_map_view->update();
		});
	}

	save_current_sky_button = new QPushButton(_retail ? "Save Project Lighting" : "Save Light(Write DBCs)", this);
	save_current_sky_button->setEnabled(false);
	light_editing_layout->addWidget(save_current_sky_button);
	if (_retail) light_editing_layout->addWidget(deleteSkyButton);

	QGroupBox* global_values_group = new QGroupBox(QObject::tr("Global settings"), this);
	// alpha_values_group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	// auto global_values_layout = new QGridLayout(global_values_group);
	auto global_values_layout = new QFormLayout(global_values_group);

	QHBoxLayout* checkboxes_layout = new QHBoxLayout();

	global_light_chk = new QCheckBox(QObject::tr("Global Light"), this);
	QString global_light_tooltip_str = "Hint : The map's global light will be used when the player isn't within any other light radius."
																				 "\nThere can only be one g lobal Light per map"
																				 "\nGlobal Lights are defined by having X:0, Y:0, Z:0 coordinates";
	global_light_chk->setToolTip(global_light_tooltip_str);
	global_light_chk->setDisabled(true);
	// global_values_layout->addRow(global_light_chk);

	zone_light_chk = new QCheckBox(QObject::tr("Zone Light"), this);
	zone_light_chk->setToolTip(QObject::tr("Hint : This light is used by a Zone Light (Polygon)."));
	zone_light_chk->setDisabled(true);
	// global_values_layout->addRow(global_light_chk);
	checkboxes_layout->addWidget(global_light_chk);
	checkboxes_layout->addWidget(zone_light_chk);

	global_values_layout->addRow(checkboxes_layout);


	name_line_edit = new QLineEdit(this);
	name_line_edit->setReadOnly(_retail);
	// name_line_edit->setDisabled(true);
	// global_values_layout->addRow("Name:", name_line_edit);

	// Create a small button
	QPushButton* save_name_button = new QPushButton(this);  // You can set any text or icon for the button
	save_name_button->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::save));
	// small_button->setFixedSize(20, 20);  // Set a small size for the button
	save_name_button->setToolTip("Save Name to \"noggit-definitions\\light_dbc_names.csv\""
															 "\nBlizzard names are datamined up to AQ40."
															"NOT YET IMPLEMENTED");
	save_name_button->setEnabled(false);

	// Create an HBoxLayout to hold the QLineEdit and button together
	QHBoxLayout* name_layout = new QHBoxLayout();
	name_layout->addWidget(new QLabel(QObject::tr("Name:")));
	name_layout->addWidget(name_line_edit);
	name_layout->addWidget(save_name_button);

	global_values_layout->addRow(name_layout);

	pos_x_spin = new QDoubleSpinBox(this);
	pos_x_spin->setRange(-17066.66656 * 2, 17066.66656 * 2); // size = �17066.66656
	pos_x_spin->setValue(0);
	pos_x_spin->setSingleStep(50);
	pos_x_spin->setEnabled(false);
	global_values_layout->addRow(QObject::tr("Position X:"), pos_x_spin);

	pos_y_spin = new QDoubleSpinBox(this);
	pos_y_spin->setRange(-17066.66656 * 2, 17066.66656 * 2); // size = �17066.66656
	pos_y_spin->setValue(0);
	pos_y_spin->setSingleStep(50);
	pos_y_spin->setEnabled(false);
	global_values_layout->addRow(QObject::tr("Position Y:"), pos_y_spin);

	pos_z_spin = new QDoubleSpinBox(this);
	pos_z_spin->setRange(-17066.66656 * 2, 17066.66656*2); // ???? highest seen in 3.3.5 is 33,360
	pos_z_spin->setValue(0);
	pos_z_spin->setSingleStep(50);
	pos_z_spin->setEnabled(false);
	global_values_layout->addRow(QObject::tr("Position Z:"), pos_z_spin);
	
	inner_radius_spin = new QDoubleSpinBox(this);
	inner_radius_spin->setRange(0, 100000); // max seen in dbc is 3871 (139363 �E36 )
	inner_radius_spin->setValue(0);
	inner_radius_spin->setSingleStep(50);
	inner_radius_spin->setEnabled(false);
	if (_retail) inner_radius_spin->setToolTip(QObject::tr("Raising the inner radius also expands the outer radius if needed."));
	global_values_layout->addRow(QObject::tr("Inner Radius:"), inner_radius_spin);

	outer_radius_spin = new QDoubleSpinBox(this);
	outer_radius_spin->setRange(0, 100000); // max seen in dbc is 3871 (139363 �E36 )
	outer_radius_spin->setValue(0);
	outer_radius_spin->setSingleStep(50);
	outer_radius_spin->setEnabled(false);
	if (_retail) outer_radius_spin->setToolTip(QObject::tr("Reducing the outer radius also reduces the inner radius if needed."));
	global_values_layout->addRow(QObject::tr("Outer Radius:"), outer_radius_spin);

	light_editing_layout->addWidget(global_values_group);

	// BELOW IS PARAM SPECIFIC SETTINGS
	auto warning_label = new QLabel(_retail
		? "Profile edits apply to the selected light and state."
		: "Warning : Can't currently change param id,\n changes will affect all users of this param");
	warning_label->setWordWrap(true);
	warning_label->setStyleSheet("QLabel { color : orange; }");
	light_editing_layout->addWidget(warning_label);

	light_editing_layout->addWidget(new QLabel(QObject::tr("Param Type :"), this));
	param_combobox = new QComboBox(this);
	param_combobox->setEnabled(false);
	light_editing_layout->addWidget(param_combobox);
	// NUM_SkyParamsNames
	param_combobox->addItem("Clear Weather"); // Used in clear weather.
	param_combobox->addItem("Clear Weather Underwater"); // Used in clear weather while being underwater.
	param_combobox->addItem("Storm Weather"); // Used in rainy/snowy/sandstormy weather.
	param_combobox->addItem("Storm Weather Underwater"); // Used in rainy/snowy/sandstormy weather while being underwater.
	param_combobox->addItem("Death Effect"); // ParamsDeath. Only 4 and in newer ones 3 are used as value here (with some exceptions). Changing this seems to have no effect in 3.3.5a (is death light setting hardcoded?)
	param_combobox->addItem("unknown param 1");
	param_combobox->addItem("unknown param 2");
	param_combobox->addItem("unknown param 3");

	QGroupBox* light_param_group = new QGroupBox(QObject::tr("Light Params"), this);
	_profile_controls = light_param_group;
	light_editing_layout->addWidget(light_param_group);
	auto light_param_layout = new QVBoxLayout(light_param_group);

	_nb_param_users = new QLabel(this);
	_nb_param_users->setWordWrap(true);
	light_param_layout->addWidget(_nb_param_users);
	// QGroupBox* alpha_values_group = new QGroupBox("Alpha Values", this);
	// alpha_values_group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	auto param_grid_layout = new QGridLayout;
	light_param_layout->addLayout(param_grid_layout);

	param_grid_layout->addWidget(new QLabel(QObject::tr("Glow:"), this),0,0);
	glow_slider = new QSlider(Qt::Horizontal, this);
	glow_slider->setRange(0, 100); // between 0 and 1, increases by 0.05. Multiplying everything by 100 cuz Qslider doesn't seem to support floats
	glow_slider->setTickInterval(5);
	glow_slider->setSingleStep(5);
	glow_slider->setValue(50);
	glow_slider->setEnabled(false);
	param_grid_layout->addWidget(glow_slider,0,1);

	param_grid_layout->addWidget(new QLabel(QObject::tr("Highlight Sky:"), this), 1, 0);
	highlight_sky_checkbox = new QCheckBox(this);
	highlight_sky_checkbox->setCheckState(Qt::Unchecked);
	highlight_sky_checkbox->setEnabled(false);
	param_grid_layout->addWidget(highlight_sky_checkbox, 1, 1);

	param_grid_layout->addWidget(new QLabel(QObject::tr("Skybox model:"), this), 2, 0);
	skybox_model_lineedit = new QLineEdit(this);
	skybox_model_lineedit->setEnabled(false);
	if (_retail)
	{
		skybox_model_lineedit->setPlaceholderText(QObject::tr("M2 path or FileDataID"));
		skybox_model_lineedit->setToolTip(QObject::tr("Press Enter to apply. Clear the field to remove the skybox."));
	}
	param_grid_layout->addWidget(skybox_model_lineedit, 2, 1);

	skybox_flag_1 = new QCheckBox(QObject::tr("Full day Skybox"), this);
	skybox_flag_1->setCheckState(Qt::Unchecked);
	skybox_flag_1->setEnabled(false);
	skybox_flag_1->setToolTip(QObject::tr("animation syncs with time of day (uses animation 0, time of day is just in percentage)."));
	param_grid_layout->addWidget(skybox_flag_1, 3, 0, 1, 2);
	skybox_flag_2 = new QCheckBox(QObject::tr("Combine Procedural And Skybox"), this);
	skybox_flag_2->setCheckState(Qt::Unchecked);
	skybox_flag_2->setEnabled(false);
	skybox_flag_2->setToolTip(QObject::tr("render stars, sun and moons and clouds as well."));
	param_grid_layout->addWidget(skybox_flag_2, 4, 0, 1, 2);
	

	// Alpha values ********************************************************************************************** //

	QGroupBox* alpha_values_group = new QGroupBox(QObject::tr("Alpha Values"), light_param_group);
	// light_editing_layout->addWidget(alpha_values_group);
	light_param_layout->addWidget(alpha_values_group);

	// alpha_values_group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	auto alpha_values_layout = new QGridLayout(alpha_values_group);

	alpha_values_layout->addWidget(new QLabel(QObject::tr("Shallow Water"), alpha_values_group), 0, 0);
	shallow_water_alpha_slider = new QSlider(Qt::Horizontal, alpha_values_group);
	shallow_water_alpha_slider->setRange(0, 100); // between 0 and 1, increases by 0.05. Multiplying everything by 100 cuz Qslider doesn't seem to support floats
	shallow_water_alpha_slider->setTickInterval(5);
	shallow_water_alpha_slider->setSingleStep(5);
	shallow_water_alpha_slider->setValue(100);
	shallow_water_alpha_slider->setEnabled(false);
	alpha_values_layout->addWidget(shallow_water_alpha_slider, 0, 1);

	alpha_values_layout->addWidget(new QLabel(QObject::tr("Deep Water"), alpha_values_group), 1, 0);
	deep_water_alpha_slider = new QSlider(Qt::Horizontal, alpha_values_group);
	deep_water_alpha_slider->setRange(0, 100); // between 0 and 1, increases by 0.05. Multiplying everything by 100 cuz Qslider doesn't seem to support floats
	deep_water_alpha_slider->setTickInterval(5);
	deep_water_alpha_slider->setSingleStep(5);
	deep_water_alpha_slider->setValue(100);
	deep_water_alpha_slider->setEnabled(false);
	alpha_values_layout->addWidget(deep_water_alpha_slider, 1, 1);

	alpha_values_layout->addWidget(new QLabel(QObject::tr("Shallow Ocean"), alpha_values_group), 2, 0);
	shallow_ocean_alpha_slider = new QSlider(Qt::Horizontal, alpha_values_group);
	shallow_ocean_alpha_slider->setRange(0, 100); // between 0 and 1, increases by 0.05. Multiplying everything by 100 cuz Qslider doesn't seem to support floats
	shallow_ocean_alpha_slider->setTickInterval(5);
	shallow_ocean_alpha_slider->setSingleStep(5);
	shallow_ocean_alpha_slider->setValue(100);
	shallow_ocean_alpha_slider->setEnabled(false);
	alpha_values_layout->addWidget(shallow_ocean_alpha_slider, 2, 1);

	alpha_values_layout->addWidget(new QLabel(QObject::tr("Deep Ocean"), alpha_values_group), 3, 0);
	deep_ocean_alpha_slider = new QSlider(Qt::Horizontal, alpha_values_group);
	deep_ocean_alpha_slider->setRange(0, 100); // between 0 and 1, increases by 0.05. Multiplying everything by 100 cuz Qslider doesn't seem to support floats
	deep_ocean_alpha_slider->setTickInterval(5);
	deep_ocean_alpha_slider->setSingleStep(5);
	deep_ocean_alpha_slider->setValue(100);
	deep_ocean_alpha_slider->setEnabled(false);
	alpha_values_layout->addWidget(deep_ocean_alpha_slider, 3, 1);

	// Color values ********************************************************************************************** //
	QGroupBox* color_values_group = new QGroupBox(QObject::tr("Light color values"), this);
	_color_controls = color_values_group;
	// alpha_values_group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	auto color_values_layout = new QGridLayout(color_values_group);

	for (int i = 0; i < NUM_SkyColorNames; ++i)
	{
		std::string color_name = sky_color_names_map.at(i);

		LightViewPreview* LightPrev = new LightViewPreview(tr("%1 Color").arg(QObject::tr(color_name.c_str())),
			QSize(180, LIGHT_VIEW_PREVIEW_HEIGHT));
		LightsPreview.push_back(LightPrev);
		color_values_layout->addWidget(LightPrev, i, 0);

		int availableWidth = color_values_group->width() - color_values_layout->contentsMargins().left()
							- color_values_layout->contentsMargins().right() - color_values_layout->spacing();
		int test_suggestedWidth = LightPrev->sizeHint().width();
		int test_suggestedWidth2 = LightPrev->minimumSizeHint().width();

		connect(LightPrev, &LightViewPreview::LeftClicked, [this, i, LightPrev]()
			{
				auto* param = editableParam();
				if (!param) return;
				LightViewEditor* Editor = new LightViewEditor(_map_view, param, SkyColorNames(i), this);
				Editor->setAttribute(Qt::WA_DeleteOnClose);
				ActiveEditor.push_back(Editor);
				Editor->show();

				connect(Editor, &LightViewEditor::Delete, [=](LightViewEditor* self)
					{
						std::erase(ActiveEditor, self);
					});

				connect(Editor, &LightViewEditor::UpdatePixmap, [this, LightPrev](const QPixmap Updated)
					{
						LightPrev->UpdatePixmap(Updated);
					});
			});
	}

	light_editing_layout->addWidget(color_values_group);


	connect(lightningInfoDialogButton, &QPushButton::clicked, [=]() {

		_lightning_info_dialog->show();
		});

	connect(_active_lights_tree, &QListWidget::itemDoubleClicked, this, [=](QListWidgetItem* item)
		{
			unsigned int selected_light_id = item->data(Qt::UserRole + 1).toUInt();

			Sky* sky = _map_view->getWorld()->renderer()->skies()->findSkyById(selected_light_id);
			if (sky)
				loadSelectSky(sky);
		});


	// connect(GetCurrentSkyButton, &QPushButton::clicked, [=]() {
	// 
	// 	// Sky* new_sky = _map_view->getWorld()->renderer()->skies()->findSkyWeights(map_view->getCamera()->position); // this just returns the global sky
	// 	// Sky* new_sky = _map_view->getWorld()->renderer()->skies()->findClosestSkyByDistance(map_view->getCamera()->position);
	// 	Sky* default_sky = _map_view->getWorld()->renderer()->skies()->findClosestSkyByWeight();
	// 	if (default_sky == nullptr)
	// 		return; // todo error
	// 	else
	// 	{
	// 		loadSelectSky(default_sky);
	// 	}
	// 	});

	connect(_light_tree_filter, &QLineEdit::textChanged, [=](const QString& text)
		{
			if (_retail) { refreshAtmosphereList(true); return; }
			QSignalBlocker const blocker(_light_tree);
			for (int i = 0; i < _light_tree->count(); ++i)
			{
				auto* item = _light_tree->item(i);
				item->setHidden(!item->text().contains(text, Qt::CaseInsensitive));
			}

		});

	connect(GetSelectedSkyButton, &QPushButton::clicked, [=]() 
		{
			if (auto* sky = _world->renderer()->skies()->findSkyById(selectedLightId()))
				loadSelectSky(sky);
		});

	connect(_light_tree, &QListWidget::itemDoubleClicked, this, [=](QListWidgetItem* item)
		{
			unsigned int selected_light_id = item->data(Qt::UserRole + 1).toUInt();

			Sky* sky = _map_view->getWorld()->renderer()->skies()->findSkyById(selected_light_id);
			if (sky)
				loadSelectSky(sky);
		});


	connect(addNewSkyButton, &QPushButton::clicked, [=]() {
        if (_retail)
        {
            auto* skies = _world->renderer()->skies().get();
            auto* source = skies->findSkyById(selectedLightId());
            if (!source)
                for (auto& sky : skies->skies)
                    if (sky.global) { source = &sky; break; }
            if (!source) return;
            try
            {
                auto* light = skies->addRetailLight(*source, _world->getMapID(), _map_view->getCamera()->position);
                auto* newItem = new QListWidgetItem(tr("%1 - Local Light").arg(light->Id), _light_tree);
                newItem->setData(LightIdRole, light->Id);
                if (!newItem->text().contains(_light_tree_filter->text(), Qt::CaseInsensitive))
                    _light_tree_filter->clear();
                loadSelectSky(light);
                updateLightning();
            }
            catch (std::exception const& error)
            {
                QMessageBox::warning(this, QObject::tr("Could not add light"), QString::fromUtf8(error.what()));
            }
            return;
        }

		// get selected sky to duplicate
		Sky* old_sky = nullptr;

		std::string old_name = "";

		// if there is only one light and it is global, we have nothing to duplicate from so allow user to duplicate anything
		// this is REALLY scuffed
		if (!_light_tree->count() || _light_tree->count() == 1)
		{
			if (_light_tree->count() == 1)
			{
				unsigned int old_light_id = _light_tree->item(0)->data(Qt::UserRole + 1).toUInt();

				for (Sky& sky : _map_view->getWorld()->renderer()->skies()->skies)
				{
					if (sky.Id == old_light_id)
					{
						auto test_old_sky = &sky;
						if (test_old_sky != nullptr)
						{
							if (!test_old_sky->global)
							{
								// light isn't global, we have a valid light to duplicate
								old_sky = &sky;
								old_name = _light_tree->item(0)->text().toStdString();
							}
						}
						break;
					}
				}
			}
			if (old_sky == nullptr)
			{
				// TODO input popup, allow copying a light from a dbc row id
			}
		}
		else if (_light_tree->selectedItems().size())
		{
			auto const selected_items = _light_tree->selectedItems();

			old_name = selected_items.back()->text().toStdString();
			unsigned int selected_light_id = selected_items.back()->data(Qt::UserRole + 1).toUInt();

			for (Sky& sky : _map_view->getWorld()->renderer()->skies()->skies)
			{
				if (sky.Id == selected_light_id)
				{
					old_sky = &sky;
					break;
				}
			}
		}

		if (old_sky == nullptr)
			return;

		if (old_sky->global)
		{
			QMessageBox::warning
			(nullptr
				, QObject::tr("Error")
				, QObject::tr("You cannot duplicate a Global light. "
				"There can only be one global light per map.")
				, QMessageBox::Ok
			);
		}

		unsigned int new_light_id = gLightDB.getEmptyRecordID(LightDB::ID);

		// create new sky entry (duplicate)
		Sky* new_sky = _map_view->getWorld()->renderer()->skies()->createNewSky(old_sky, new_light_id, _map_view->getCamera()->position);

		// add new item to tree
		{
			QListWidgetItem* item = new QListWidgetItem();

			std::stringstream ss;
			item->setData(Qt::UserRole + 1, QVariant(new_light_id));

			item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::sun));

			std::string new_light_name = "Noggit Copy of " + old_name;

			ss << new_light_id << "-" << new_light_name;
			item->setText(QString(ss.str().c_str()));

			_light_tree->addItem(item);

			_light_tree->setCurrentItem(item);
			_light_tree->scrollToItem(item);
		}

		// loadSelectSky(new_sky);

		});

	connect(deleteSkyButton, &QPushButton::clicked, [=]() {
        if (!_retail || !isAtmosphereEditing() || lightning_tabs->currentIndex() != 1) return;
        auto const id = _selected_sky_id;
        if (!id) return;
        auto* skies = _world->renderer()->skies().get();
        auto* light = skies->findSkyById(id);
        if (!light) return;
        if (light->global || light->zone_light)
        {
            QMessageBox::information(this, QObject::tr("Light is in use"), light->global
                ? tr("Light %1 is the global light and cannot be deleted.").arg(id)
                : tr("Light %1 is referenced by a polygon and cannot be deleted here.").arg(id));
            return;
        }
        if (QMessageBox::question(this, QObject::tr("Delete light"), tr("Remove light %1 from this project?").arg(id),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        try
        {
            clearAtmospherePin();
            closeColorEditors();
            skies->deleteRetailLight(id, _world->getMapID());
            {
                QSignalBlocker const blocker(_light_tree);
                delete findLightListItem(_light_tree, id);
            }
            clearAtmosphereSelection();
            updateLightning();
        }
        catch (std::exception const& error)
        {
            QMessageBox::warning(this, QObject::tr("Could not delete light"), QString::fromUtf8(error.what()));
        }
		});

	connect(portToSkyButton, &QPushButton::clicked, [=]() {
					// 
					// _map_view->_camera.position = _curr_sky->pos;
					// _map_view->_camera.position.z += 100;
					// get terrain's height for Z axis.
					// auto chunk = _world->getChunkAt(glm::vec3(_curr_sky->pos.x, _curr_sky->pos.y, _curr_sky->pos.z)); // need to load tile first
					// if (chunk != nullptr)
					// _map_view->_camera.position.z = chunk->getMaxHeight() + 20.0f; 
					// TODO : initialize

		});

	connect(param_combobox, qOverload<int>(&QComboBox::currentIndexChanged), [this](int index) {
		
		Sky* curr_sky = get_selected_sky();

		if (!curr_sky)
		{
			assert(false);
			return;
		}
		if (index < 0 || !curr_sky->skyParams[index])
			return;

		closeColorEditors();
		curr_sky->curr_sky_param = index;
		load_light_param(index);

		// update rendering to selected param
		updateLightning();

		});

	connect(save_current_sky_button, &QPushButton::clicked, [=]() {
		Sky* curr_sky = get_selected_sky();
		if (!curr_sky)
		{
			assert(false);
			return;
		}
		if (!_retail) { curr_sky->save_to_dbc(); return; }
		closeColorEditors();
		try
		{
			_world->renderer()->skies()->saveRetailLighting(*curr_sky);
			load_light_param(param_combobox->currentIndex());
			updateLightning();
			refreshRetailLightingSource();
			QMessageBox::information(this, QObject::tr("Lighting saved"), QObject::tr("Saved to project DB2 files in dbfilesclient."));
		}
		catch (std::exception const& error)
		{
			QMessageBox::warning(this, QObject::tr("Could not save lighting"), QString::fromUtf8(error.what()));
		}
		});

	connect(pos_x_spin, qOverload<double>(&QDoubleSpinBox::valueChanged), [&](double v) {
		if (auto* light = get_selected_sky())
		{
			light->pos.x = v;
			updateLightning();
			if (_retail) refreshLightPlacement();
		}

		});

	connect(pos_y_spin, qOverload<double>(&QDoubleSpinBox::valueChanged), [&](double v) {
		if (auto* light = get_selected_sky())
		{
			light->pos.z = v;
			updateLightning();
			if (_retail) refreshLightPlacement();
		}
		});

	connect(pos_z_spin, qOverload<double>(&QDoubleSpinBox::valueChanged), [&](double v) {
		if (auto* light = get_selected_sky())
		{
			light->pos.y = v;
			updateLightning();
			if (_retail) refreshLightPlacement();
		}
		});

	connect(inner_radius_spin, qOverload<double>(&QDoubleSpinBox::valueChanged), [&](double v) {
		auto* light = get_selected_sky();
		if (!light) return;
		light->r1 = v;
		if (_retail && light->r1 > light->r2)
		{
			QSignalBlocker const blocker(outer_radius_spin);
			outer_radius_spin->setValue(v);
			light->r2 = outer_radius_spin->value();
		}
		updateLightning();
		});

	connect(outer_radius_spin, qOverload<double>(&QDoubleSpinBox::valueChanged), [&](double v) {
		auto* light = get_selected_sky();
		if (!light) return;
		light->r2 = v;
		if (_retail)
		{
			QSignalBlocker const outerBlocker(outer_radius_spin);
			outer_radius_spin->setValue(std::max(0.01, v));
			light->r2 = outer_radius_spin->value();
			if (light->r1 > light->r2)
			{
				QSignalBlocker const innerBlocker(inner_radius_spin);
				inner_radius_spin->setValue(outer_radius_spin->value());
				light->r1 = inner_radius_spin->value();
			}
		}
		updateLightning();
		});

	connect(glow_slider, &QSlider::valueChanged, [&](int v) {
		if (auto* param = editableParam()) param->set_glow(v / 100.f);
		updateLightning();
		});
	
	connect(highlight_sky_checkbox, &QCheckBox::stateChanged, [&](int state) {
		if (auto* param = editableParam()) param->set_highlight_sky(state == Qt::Checked);
		updateLightning();
		});

	connect(shallow_water_alpha_slider, &QSlider::valueChanged, [&](int v) {
		if (auto* param = editableParam()) param->set_river_shallow_alpha(v / 100.f);
		updateLightning();
		});

	connect(deep_water_alpha_slider, &QSlider::valueChanged, [&](int v) {
		if (auto* param = editableParam()) param->set_river_deep_alpha(v / 100.f);
		updateLightning();
		});

	connect(shallow_ocean_alpha_slider, &QSlider::valueChanged, [&](int v) {
		if (auto* param = editableParam()) param->set_ocean_shallow_alpha(v / 100.f);
		updateLightning();
		});

	connect(deep_ocean_alpha_slider, &QSlider::valueChanged, [&](int v) {
		if (auto* param = editableParam()) param->set_ocean_deep_alpha(v / 100.f);
		updateLightning();
		});

	if (_retail)
		connect(skybox_model_lineedit, &QLineEdit::editingFinished, this, [this] {
			if (!skybox_model_lineedit->isModified()) return;
			auto* param = editableParam();
			if (!param) return;
			auto text = skybox_model_lineedit->text().trimmed();
			if (text.isEmpty()) param->skybox.reset();
			else
			{
				auto client = Noggit::Project::CurrentProject::get()->ClientData;
				bool numeric = false;
				auto id = text.toUInt(&numeric);
				using BlizzardArchive::Listfile::FileKey;
				FileKey key = numeric ? FileKey(id)
					: FileKey(BlizzardArchive::ClientData::normalizeFilenameInternal(text.toStdString()));
				key.deduceOtherComponent(client->listfile());
				if (!key.hasFileDataID() || !key.hasFilepath() || !key.filepath().ends_with(".m2") || !client->exists(key))
				{
					load_light_param(param_combobox->currentIndex());
					QMessageBox::warning(this, QObject::tr("Invalid skybox"), QObject::tr("Choose an M2 model from the active client's listfile."));
					return;
				}
				param->skybox.emplace(key, _world->getRenderContext());
			}
			param->retailSkyboxEdited = true;
			load_light_param(param_combobox->currentIndex());
			updateLightning();
		});
	else
		connect(skybox_model_lineedit, &QLineEdit::textChanged, this, [this](QString const& text) {
			if (auto* param = editableParam())
			{
				if (text.isEmpty()) param->skybox.reset();
				else param->skybox.emplace(text.toStdString(), _world->getRenderContext());
				updateLightning();
			}
		});

	auto setSkyboxFlag = [this](int flag, bool enabled) {
		if (auto* param = editableParam())
		{
			if (enabled) param->skyboxFlags |= flag;
			else param->skyboxFlags &= ~flag;
			param->retailSkyboxEdited = _retail;
			updateLightning();
		}
	};
	connect(skybox_flag_1, &QCheckBox::toggled, this, [=](bool checked) { setSkyboxFlag(LIGHT_SKYBOX_FULL_DAY, checked); });
	connect(skybox_flag_2, &QCheckBox::toggled, this, [=](bool checked) { setSkyboxFlag(LIGHT_SKYBOX_COMBINE, checked); });

	// connect(floats_editor_button, &QPushButton::clicked, [=]() {
	// LightFloatsEditor * Editor = new LightFloatsEditor(_map_view, _curr_sky->skyParams[param_combobox->currentIndex()], this);
	// 
	// 	Editor->show();
	// );

}

void LightEditor::clearAtmospherePin()
{
	if (_hold_atmosphere && _hold_atmosphere->isChecked())
		_hold_atmosphere->setChecked(false);
}

void LightEditor::refreshAtmosphereList(bool force)
{
	if (!_atmosphere_scope || !_world->renderer()->skies()) return;
	bool const nearby = _atmosphere_scope->currentIndex() == 0;
	auto const camera = _map_view->getCamera()->position;
	if (!force)
	{
		if (_retail_source->currentIndex() != 0 || lightning_tabs->currentIndex() != 0) return;
		if (_atmosphere_list_origin && (!nearby || glm::distance(camera, *_atmosphere_list_origin) < 32.f)) return;
	}
	_atmosphere_list_origin = camera;
	int const listed = selectedLightId();
	int const selection = listed ? listed : _selected_sky_id;
	auto const query = _light_tree_filter->text().trimmed();
	auto const& skies = *_world->renderer()->skies();
	struct Entry { Sky const* sky; QString name; float distance; };
	std::vector<Entry> entries;
	// Distance to a zone's horizontal/vertical bounds also finds polygons
	// whose Light record is centered far away from the edited area.
	std::map<int, float> zoneDistances;
	if (nearby)
		for (auto const& zone : skies.zoneLightsWotlk)
		{
			glm::vec3 lo{zone._extents[0].x, zone.zMin, zone._extents[0].y};
			glm::vec3 hi{zone._extents[1].x, zone.zMax, zone._extents[1].y};
			float const distance = glm::distance(camera, glm::clamp(camera, glm::min(lo,hi), glm::max(lo,hi)));
			auto [it, added] = zoneDistances.try_emplace(zone.lightId, distance);
			if (!added) it->second = std::min(it->second, distance);
		}
	for (auto const& sky : skies.skies)
	{
		auto name = QStringLiteral("%1 - %2").arg(sky.Id)
			.arg(QString::fromStdString(getLightName(sky.Id, sky.global, sky.zone_light)));
		if (!name.contains(query, Qt::CaseInsensitive)) continue;
		float distance = sky.global ? std::numeric_limits<float>::max()
		                            : std::max(0.f, glm::distance(camera, sky.pos) - sky.r2);
		if (auto it = zoneDistances.find(sky.Id); it != zoneDistances.end())
			distance = std::min(distance, it->second);
		entries.push_back({&sky, name, distance});
	}
	std::sort(entries.begin(), entries.end(), [nearby](auto const& a, auto const& b) {
		if (nearby && a.distance != b.distance) return a.distance < b.distance;
		return a.sky->Id < b.sky->Id;
	});
	QSignalBlocker const block(_light_tree);
	_light_tree->clear();
	for (size_t i = 0; i < entries.size(); ++i)
	{
		auto const& entry = entries[i];
		if (nearby && i >= 64 && entry.sky->Id != selection) continue;
		auto label = entry.name;
		if (nearby && !entry.sky->global) label += tr(" · %1 m").arg(entry.distance, 0, 'f', 0);
		auto* item = new QListWidgetItem(label, _light_tree);
		item->setData(LightIdRole, entry.sky->Id);
		if (entry.sky->global) item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::sun));
	}
	selectLightListItem(_light_tree, selection, false);
}

bool LightEditor::pickAtmosphere(glm::vec2 mouse, glm::vec2 viewport, glm::mat4 const& viewProjection,
                                 std::optional<glm::vec3> terrainHit, bool currentOnly)
{
	if (!_retail || !_world->renderer()->skies() || !(viewport.x > 0 && viewport.y > 0)) return false;
	auto* renderer = _world->renderer();
	auto& skies = *renderer->skies();
	if (!renderer->previewLocalDb2Lights) return false;
	int const id = skies.volumeAt(mouse, viewport, viewProjection, _map_view->getCamera()->position,
	                              renderer->cullDistance(), terrainHit, currentOnly, renderer->selectedAtmosphereLight().value_or(0));
	if (!id) return false;
	_retail_source->setCurrentIndex(0);
	_light_tree_filter->clear();
	if (auto* sky = skies.findSkyById(id))
	{
		loadSelectSky(sky);
		return true;
	}
	return false;
}

void LightEditor::loadSelectSky(Sky* _curr_sky)
{
	assert(_curr_sky->getId());
	if (!_curr_sky->getId())
		return;

	closeColorEditors();
	if (_retail)
	{
		if (auto* previous = get_selected_sky(); previous && previous != _curr_sky)
			previous->curr_sky_param = SKY_PARAM_CLEAR;
		selectRetailLight(_curr_sky->Id);
		_world->renderer()->selectAtmosphereLight(_curr_sky->Id);
		_zone_light_vertex_label->hide();
		_delete_retail_light->setEnabled(!_curr_sky->global && !_curr_sky->zone_light);
		_delete_retail_light->setToolTip(_curr_sky->global ? tr("The map uses this global atmosphere.")
		    : _curr_sky->zone_light ? tr("A ZoneLight polygon uses this atmosphere.") : tr("Remove this local light from the project (Del)."));
	}
	_selected_sky_id = _curr_sky->getId();
	if (_hold_atmosphere && _hold_atmosphere->isChecked())
		_world->renderer()->skies()->holdAtmosphere(_selected_sky_id);
	// Sky* curr_sky = get_selected_sky();

	QSignalBlocker const _1(pos_x_spin);
	QSignalBlocker const _2(pos_y_spin);
	QSignalBlocker const _3(pos_z_spin);
	QSignalBlocker const _4(inner_radius_spin);
	QSignalBlocker const _5(outer_radius_spin);


	// disable combobox param items if param is not set or doesn't exist
	// in the future allow to add/edit param id
	for (int i = 0; i < NUM_SkyParamsNames; ++i)
	{
		auto sky_param = _curr_sky->skyParams[i];
		if (auto* model = qobject_cast<QStandardItemModel*>(param_combobox->model()))
			if (auto* item = model->item(i)) item->setEnabled(sky_param != 0);
	}

	if (_retail) lightning_tabs->setTabEnabled(1, true);
	_light_editing_widget->setEnabled(true);
	lightning_tabs->setCurrentWidget(_light_editing_widget);

	bool const fallback = _retail && _curr_sky->global && _world->renderer()->skies()->using_fallback_global;
	save_current_sky_button->setEnabled(!fallback);
	// maybe move the inits to a separate function
	// global values
	std::string light_name = getLightName(_curr_sky->Id, _curr_sky->global, _curr_sky->zone_light);

	std::stringstream ss;
	if (_retail) ss << (_curr_sky->global ? "Global" : _curr_sky->zone_light ? "Zone" : "Local") << " DB2 Light ";
	ss << _curr_sky->Id << " - " << light_name;
	if (_curr_sky->global && _map_view->getWorld()->renderer()->skies()->using_fallback_global)
		ss << " (Fallback)";
	if (_retail && _curr_sky->zone_light)
	{
		QStringList zones;
		for (auto const& zone : _world->renderer()->skies()->zoneLightsWotlk)
			if (zone.lightId == _curr_sky->Id)
				zones << tr("ZoneLight %1 %2 (height %3 to %4)").arg(zone.id)
					.arg(QString::fromStdString(zone.name)).arg(zone.zMin).arg(zone.zMax);
		if (!zones.isEmpty()) ss << "\n" << zones.front().toStdString() << "\nDrag a boundary vertex to reshape the zone.";
		if (zones.size() > 1) ss << tr(" and %1 more").arg(zones.size() - 1).toStdString();
		lightid_label->setToolTip(zones.join("\n"));
	}
	else lightid_label->setToolTip({});
	lightid_label->setWordWrap(true);
	lightid_label->setText(QString::fromStdString(ss.str()));

	// name_line_edit->setText(QString::fromStdString(_curr_sky->name));
	name_line_edit->setText(QString::fromStdString(light_name));

	global_light_chk->setChecked(_curr_sky->global);
	pos_x_spin->setEnabled(!_curr_sky->global);
	pos_y_spin->setEnabled(!_curr_sky->global);
	pos_z_spin->setEnabled(!_curr_sky->global);
	inner_radius_spin->setEnabled(!_curr_sky->global);
	outer_radius_spin->setEnabled(!_curr_sky->global);

	zone_light_chk->setChecked(_curr_sky->zone_light);

	pos_x_spin->setValue(_curr_sky->pos.x);
	pos_y_spin->setValue(_curr_sky->pos.z); // swap Z and Y
	pos_z_spin->setValue(_curr_sky->pos.y);
	inner_radius_spin->setValue(_curr_sky->r1);
	outer_radius_spin->setValue(_curr_sky->r2);

	param_combobox->setEnabled(true);

	{
	  QSignalBlocker const __(param_combobox);
	  param_combobox->setCurrentIndex(_curr_sky->curr_sky_param);
	}

	load_light_param(param_combobox->currentIndex());
	updateLightning();
	if (_retail)
	{
		for (auto* parent = parentWidget(); parent; parent = parent->parentWidget())
		{
			if (auto* scroll = qobject_cast<QScrollArea*>(parent))
			{
				scroll->ensureWidgetVisible(lightid_label, 0, 4);
				break;
			}
		}
	}
}

void LightEditor::UpdateToolTime()
{
	QSignalBlocker const blocker(_lightning_info_dialog->_time_dial);
	_lightning_info_dialog->_time_dial->setValue(_map_view->getWorld()->time);

	QSignalBlocker TimeHourBlocker(_lightning_info_dialog->TimeSelectorHour);
	QSignalBlocker TimeminutesBlocker(_lightning_info_dialog->TimeSelectorMin);

	int ConvertedTime = _map_view->getWorld()->time * (24 * 60) / MAX_TIME_VALUE;

	int Hour = floor(ConvertedTime / 60);
	int Min = ConvertedTime % 60;

	_lightning_info_dialog->TimeSelectorHour->setValue(Hour);
	_lightning_info_dialog->TimeSelectorMin->setValue(Min);

	UpdateWorldTime();
	if (_retail) refreshLightPlacement();
}

void LightEditor::updateActiveLights()
{
	if (_retail) { refreshRetailLightingSource(); refreshAtmosphereList(); refreshLightPlacement(); }
	int const id = _retail ? selectedLightId() : 0;
	QSignalBlocker const blocker(_active_lights_tree);
	_active_lights_tree->clear();
	
	Sky* global_sky = nullptr;

	// if we have one light with 1.0 global is entirely replaced, otherwise they are blended with global.
	bool use_global = true;

	int active_count = 0;
	for (auto& sky : _map_view->getWorld()->renderer()->skies()->skies)
	{
		if (sky.global)
			global_sky = &sky;

		// global always has weight 0.0f
		if (sky.weight > 0.f)
		{
			if (sky.weight == 1.0f)
				use_global = false;

			// create item, copypasta from the other tree widget
			QListWidgetItem* item = new QListWidgetItem();

			std::stringstream ss;
			unsigned int light_id = sky.getId();
			item->setData(Qt::UserRole + 1, QVariant(light_id));

			std::string const light_name = getLightName(light_id, false, sky.zone_light);
			// std::string const sky_percent = std::to_string(sky.weight * 100.0f) + "% :";

			ss << "[" << std::fixed << std::setprecision(1) << (sky.weight * 100.0f);
			ss << "%] " << light_id << "-" << light_name;
			item->setText(QString(ss.str().c_str()));
			_active_lights_tree->addItem(item);
			active_count++;
		}
	}

	if (use_global && global_sky)
	{
		QListWidgetItem* item = new QListWidgetItem();

		std::stringstream ss;
		unsigned int light_id = global_sky->getId();
		item->setData(Qt::UserRole + 1, QVariant(light_id));

		std::string const light_name = getLightName(light_id, true);

		ss << "[Global] " << light_id << "-" << light_name;
		item->setText(QString(ss.str().c_str()));
		_active_lights_tree->addItem(item);

		// item->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::sun));
	}

	if (_retail) selectLightListItem(_active_lights_tree, id, false);
}

void Noggit::Ui::Tools::LightEditor::updateLightningInfo()
{
	Skies* const skies = _map_view->getWorld()->renderer()->skies().get();

	Sky* const highest_weight_sky = _map_view->getWorld()->renderer()->skies()->findClosestSkyByWeight();
	if (!highest_weight_sky)
	{
		_lightning_info_dialog->_highest_weight_sky_label->clear();
		return;
	}

	std::string light_name = getLightName(highest_weight_sky->Id, highest_weight_sky->global, highest_weight_sky->zone_light);
	std::stringstream ss;
	ss << highest_weight_sky->Id << "-" << light_name;
	_lightning_info_dialog->_highest_weight_sky_label->setText(QString::fromStdString(ss.str().c_str()));

	// color params
	for (int i = 0; i < NUM_SkyColorNames; ++i)
	{
		QLabel* colorIconLabel = _lightning_info_dialog->_current_lightning_colors_labels[i];
		QPixmap colorIcon(16, 16);  // Create a 16x16 px pixmap
		// colorIcon.fill(Qt::transparent);  // Transparent background

		glm::vec3 color = skies->color_set[i];

		QColor customColor = QColor::fromRgbF(color.r, color.g, color.b);

		QPainter painter(&colorIcon);
		painter.setBrush(QBrush(customColor));
		painter.setPen(Qt::NoPen);
		painter.drawRect(0, 0, 16, 16);
		colorIconLabel->setPixmap(colorIcon);
		std::stringstream ss;
		ss << "R:" << (int)(color.r * 255.f);
		ss << "\nG:" << (int)(color.g * 255.f);
		ss << "\nB:" << (int)(color.b * 255.f);
		colorIconLabel->setToolTip(ss.str().c_str());
	}
	// float params
	{
		float fog_distance = skies->fog_distance_end();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_FOG_DISTANCE]->setText(QString::number(fog_distance, 'f', 2));

		// actual value in storage is multiplier, not start distance
		float fog_multiplier = skies->fog_distance_multiplier();
		float fog_start_distance = skies->fog_distance_start();
		// display format : 16000 (0.1)
		QString formattedString = QString("%1 (%2)").arg(QString::number(fog_multiplier, 'f', 2)).arg(QString::number(fog_start_distance, 'f', 2));
		auto debug_str = formattedString.toStdString();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_FOG_MULTIPLIER]->setText(formattedString);

		float celestial_glow= skies->celestial_glow();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_CELESTIAL_GLOW]->setText(QString::number(celestial_glow, 'f', 2));

		float cloud_density = skies->cloud_density();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_CLOUD_DENSITY]->setText(QString::number(cloud_density, 'f', 2));

		float float_param_unk4 = skies->unknown_float_param4();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_UNK_FLOAT_PARAM_4]->setText(QString::number(float_param_unk4, 'f', 2));

		float float_param_unk5 = skies->unknown_float_param5();
		_lightning_info_dialog->_current_lightning_floats_labels[SKY_UNK_FLOAT_PARAM_5]->setText(QString::number(float_param_unk5, 'f', 2));
	}
	// light params
	{
		_lightning_info_dialog->_river_shallow_alpha_label_label->setText(QString::number(skies->river_shallow_alpha(), 'f', 2));
		_lightning_info_dialog->_river_deep_alpha_label->setText(QString::number(skies->river_deep_alpha(), 'f', 2));
		_lightning_info_dialog->_ocean_shallow_alpha_label->setText(QString::number(skies->ocean_shallow_alpha(), 'f', 2));
		_lightning_info_dialog->_ocean_deep_alpha_label->setText(QString::number(skies->ocean_deep_alpha(), 'f', 2));
		_lightning_info_dialog->_glow_label->setText(QString::number(skies->glow(), 'f', 2));

		auto param_opt = highest_weight_sky->getCurrentParam();
		if (param_opt.has_value())
		{
			SkyParam* sky_param = param_opt.value();
			bool highlight = sky_param->highlight_sky();
			_lightning_info_dialog->_highlight_label->setText(highlight ? "True" : "False");
		}

	}
}

void LightEditor::updateLightning()
{
	auto* skies = _world->renderer()->skies().get();
	skies->force_update();
	if (_retail)
	{
		skies->findSkyWeights(_map_view->getCamera()->position);
		updateActiveLights();
	}
	updateLightningInfo();

}

std::string LightEditor::getLightName(int light_id, bool global, bool light_zone)
{
	std::string light_name = "Unnamed Light";
	if (light_names_map.contains(light_id))
	{
		auto new_name = light_name = light_names_map.at(light_id);
		if (!new_name.empty())
		{
			// can try to get from area in the future
			light_name = new_name;
		}
	}
	else if (global)
		light_name = "Global Light";
	else if (light_zone)
		light_name = "Unnamed Zone Light";

	return light_name;
}

void LightEditor::UpdateWorldTime()
{
	if (ActiveEditor.size() == 0)
		return;

	for (int i = 0; i < ActiveEditor.size(); ++i)
		ActiveEditor[i]->UpdateWorldTime();
}

int LightEditor::selectedLightId() const
{
	if (_retail)
		if (int const id = selectedLightListId(_active_lights_tree)) return id;
	return selectedLightListId(_light_tree);
}

void LightEditor::selectRetailLight(int id, bool scrollToItem)
{
	selectLightListItem(_light_tree, id, scrollToItem);
	selectLightListItem(_active_lights_tree, id, scrollToItem);
}

std::optional<glm::vec3> LightEditor::movableLightPosition(std::uint64_t* selectionKey) const
{
  if (!_retail)
    return std::nullopt;

  if (isMapPointEditing() && _inspected_map_point && _map_point_position)
  {
    if (selectionKey)
      *selectionKey = (std::uint64_t{1} << 32) | *_inspected_map_point;
    return _map_point_position();
  }

  if (!isAtmosphereEditing() || lightning_tabs->currentIndex() != 1 || _world->renderer()->selectedZoneLightVertex)
    return std::nullopt;

  auto const* light = get_selected_sky();
  if (!light || light->global)
    return std::nullopt;
  if (selectionKey)
    *selectionKey = static_cast<std::uint32_t>(light->Id);
  return light->pos;
}

void LightEditor::moveSelectedLight(glm::vec3 const& position)
{
  if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)
      || !movableLightPosition())
    return;
  if (isMapPointEditing())
  {
    _move_map_point(position);
    return;
  }

  auto* light = get_selected_sky();
  QDoubleSpinBox* fields[] = {pos_x_spin, pos_z_spin, pos_y_spin};
  auto bounded = position;
  for (int axis = 0; axis < 3; ++axis)
    bounded[axis] = static_cast<float>(std::clamp(static_cast<double>(position[axis]), fields[axis]->minimum(), fields[axis]->maximum()));
  if (bounded == glm::vec3(0.0f) || bounded == light->pos)
    return;
  light->pos = bounded;
  for (int axis = 0; axis < 3; ++axis)
  {
    QSignalBlocker const block(fields[axis]);
    fields[axis]->setValue(bounded[axis]);
  }
  updateLightning();
  refreshLightPlacement();
  _map_view->update();
}

Sky* Noggit::Ui::Tools::LightEditor::get_selected_sky() const
{
	if(!_selected_sky_id)
		return nullptr;

	return _map_view->getWorld()->renderer()->skies()->findSkyById(_selected_sky_id);
}

SkyParam* LightEditor::editableParam()
{
	auto* light = get_selected_sky();
	if (!light) return nullptr;
	int slot = param_combobox->currentIndex();
	if (_retail) return light->editRetailParam(slot);
	return light->getParam(slot).value_or(nullptr);
}

void LightEditor::closeColorEditors()
{
	while (!ActiveEditor.empty())
	{
		auto* editor = ActiveEditor.back();
		ActiveEditor.pop_back();
		editor->close();
	}
}

void LightEditor::clearAtmosphereSelection()
{
	if (!_retail) return;
	clearAtmospherePin();
	closeColorEditors();
	if (auto* light = get_selected_sky())
	{
		if (light->curr_sky_param != SKY_PARAM_CLEAR)
		{
			light->curr_sky_param = SKY_PARAM_CLEAR;
			_world->renderer()->skies()->force_update();
		}
		QSignalBlocker const blocker(param_combobox);
		param_combobox->setCurrentIndex(SKY_PARAM_CLEAR);
	}
	_selected_sky_id = 0;
	selectRetailLight(0);
	_world->renderer()->selectAtmosphereLight(std::nullopt);
	_zone_light_vertex_label->hide();
	_delete_retail_light->setEnabled(false);
	bool const leavingDetails = lightning_tabs->currentIndex() == 1;
	QSignalBlocker const blocker(lightning_tabs);
	lightning_tabs->setCurrentIndex(0);
	lightning_tabs->setTabEnabled(1, false);
	if (leavingDetails && isAtmosphereEditing())
	{
		lightning_tabs->updateGeometry();
		refreshAtmosphereList(true);
	}
	refreshLightPlacement();
}

void LightEditor::showZoneLightVertex(unsigned zoneId, unsigned pointId, glm::vec2 position)
{
	auto* renderer = _world->renderer();
	bool const changedSelection = renderer->selectedZoneLightVertex != ZoneLightVertex{zoneId, pointId};
	renderer->selectedZoneLightVertex = ZoneLightVertex{zoneId, pointId};
	_zone_light_vertex_label->setText(tr("Zone %1, vertex %2\nX %3, Y %4").arg(zoneId).arg(pointId)
		.arg(position.x, 0, 'f', 2).arg(position.y, 0, 'f', 2));
	_zone_light_vertex_label->show();
	if (changedSelection) refreshLightPlacement();
	_map_view->update();
}

bool LightEditor::canUndoZoneLightVertex() const
{
	return isAtmosphereEditing() && _world->renderer()->skies()->canUndoZoneVertexMove();
}

bool LightEditor::undoZoneLightVertex()
{
	if (!canUndoZoneLightVertex()) return false;
	auto& skies = *_world->renderer()->skies();
	auto const vertex = skies.undoZoneVertexMove();
	if (!vertex) return false;
	auto const zone = std::ranges::find(skies.zoneLightsWotlk, vertex->zoneId, &ZoneLight::id);
	if (zone != skies.zoneLightsWotlk.end())
	{
		if (zone->lightId != _selected_sky_id)
			if (auto* sky = skies.findSkyById(zone->lightId))
				loadSelectSky(sky);
		if (auto const point = skies.zoneVertexPosition(*vertex))
			showZoneLightVertex(vertex->zoneId, vertex->pointId, {point->x, point->z});
	}
	updateLightning();
	return true;
}

void LightEditor::clearViewportSelection()
{
	if (!_retail) return;
	if (isAtmosphereEditing()) clearAtmosphereSelection();
	if (_inspected_map_point && _clear_map_point) _clear_map_point();
	if (_terrain_target)
	{
		_terrain_target.reset();
		_world->renderer()->inspectedShadowPosition.reset();
		refreshRetailLightingSource();
	}
	refreshLightPlacement();
	_map_view->update();
}

void LightEditor::load_light_param(int param_id)
{
	Sky* curr_sky = get_selected_sky();

	if (!curr_sky)
	{
		assert(false);
		return;
	}

	auto param_opt = curr_sky->getParam(param_id);
	bool const editable = param_opt.has_value()
		&& !(_retail && curr_sky->global && _world->renderer()->skies()->using_fallback_global);
	_profile_controls->setEnabled(editable);
	_color_controls->setEnabled(editable);
	if (!param_opt.has_value())
	{
		_nb_param_users->setText(QObject::tr("This light has no profile for the selected state."));
		return;
	}

	SkyParam * sky_param = param_opt.value();

	QSignalBlocker const _1(glow_slider);
	QSignalBlocker const _2(highlight_sky_checkbox);
	QSignalBlocker const _3(shallow_water_alpha_slider);
	QSignalBlocker const _4(deep_water_alpha_slider);
	QSignalBlocker const _5(shallow_ocean_alpha_slider);
	QSignalBlocker const _6(deep_ocean_alpha_slider);

	QSignalBlocker const _7(skybox_model_lineedit);
	QSignalBlocker const _8(skybox_flag_1);
	QSignalBlocker const _9(skybox_flag_2);
	
	int nb_user = 0;
	try
	{
		DBCFile::Record data = gLightDB.getByID(curr_sky->Id);

		for (DBCFile::Iterator i = gLightDB.begin(); i != gLightDB.end(); ++i)
		{
			for (int l = 0; l < NUM_SkyParamsNames; l++)
			{
				if (i->getInt(LightDB::DataIDs + l) == data.getInt(LightDB::DataIDs + param_combobox->currentIndex()))
					nb_user++;
			}
		}
	}
	catch (...)
	{

	}
	
	std::stringstream ss;
	ss << "LightParam Id : " << sky_param->Id << "\nThis param is used " << nb_user << " times.";
	_nb_param_users->setText(QString::fromStdString(ss.str().c_str()));
	
	glow_slider->setSliderPosition(sky_param->glow() * 100);
	glow_slider->setEnabled(true);
	highlight_sky_checkbox->setChecked(sky_param->highlight_sky());
	highlight_sky_checkbox->setEnabled(true);
		// alpha values
	shallow_water_alpha_slider->setSliderPosition(sky_param->river_shallow_alpha() * 100);
	shallow_water_alpha_slider->setEnabled(true);
	deep_water_alpha_slider->setSliderPosition(sky_param->river_deep_alpha() * 100);
	deep_water_alpha_slider->setEnabled(true);
	shallow_ocean_alpha_slider->setSliderPosition(sky_param->ocean_shallow_alpha() * 100);
	shallow_ocean_alpha_slider->setEnabled(true);
	deep_ocean_alpha_slider->setSliderPosition(sky_param->ocean_deep_alpha() * 100);
	deep_ocean_alpha_slider->setEnabled(true);
	// color values
	for (int i = 0; i < NUM_SkyColorNames; ++i)
	{
	  LightsPreview[i]->SetPreview(sky_param->colorRows[i]);
	  //_color_value_Buttons[i]->setText(QString::fromStdString(std::format("{} / 16 values", sky_param->colorRows[i].size())));
	}
	
	// skybox
	skybox_model_lineedit->setText("");
	if (sky_param->skybox.has_value())
	{
	  skybox_model_lineedit->setText(QString::fromStdString(sky_param->skybox.value().model.get()->file_key().filepath()));
	}
	skybox_model_lineedit->setEnabled(true);
	
	skybox_flag_1->setChecked(false);
	skybox_flag_2->setChecked(false);

	if (sky_param->skyboxFlags & (1 << 0))
	  skybox_flag_1->setChecked(true);

	if (sky_param->skyboxFlags & (1 << 1))
	  skybox_flag_2->setChecked(true);

	skybox_flag_1->setEnabled(!_retail || sky_param->skybox.has_value());
	skybox_flag_2->setEnabled(!_retail || sky_param->skybox.has_value());

}

Noggit::Ui::Tools::LightningInfoDialog::LightningInfoDialog(LightEditor* editor, QWidget* parent)
	:_editor(editor)
	, QWidget(parent)
{
	setWindowTitle(QObject::tr("Lightning Info"));
	setWindowFlags(Qt::Dialog);
	
	auto main_layout = new QHBoxLayout(this);

	auto layout_column1 = new QVBoxLayout(this);
	main_layout->addLayout(layout_column1);
	// layout_column1->setDirection(QBoxLayout::TopToBottom);
	auto layout_column2 = new QVBoxLayout(this);
	main_layout->addLayout(layout_column2);
	// layout_column2->setDirection(QBoxLayout::TopToBottom);
	auto layout_column3 = new QVBoxLayout(this);
	main_layout->addLayout(layout_column3);
	// layout_column3->setDirection(QBoxLayout::TopToBottom);

	// initialize widgets /////

	layout_column1->addWidget(new QLabel(QObject::tr("Set current time :"), this));
	_time_dial = new QDial(this);
	layout_column1->addWidget(_time_dial);
	_time_dial->setRange(0, DAY_DURATION); // Time Values from 0 to 2880 where each number represents a half minute from midnight to midnight
	_time_dial->setWrapping(true);
	_time_dial->setSliderPosition((int)_editor->_world->time); // to get ingame orientation
	// _time_dial->setInvertedAppearance(true); // sets the position at top
	_time_dial->setToolTip(QObject::tr("Time (24hours)"));
	_time_dial->setSingleStep(180); // ticks are 360 units (1/8 = 3 hours)

	TimeSelectorHour = new QSpinBox(this);
	TimeSelectorHour->setMinimum(0);
	TimeSelectorHour->setMaximum(23);

	TimeSelectorMin = new QSpinBox(this);
	TimeSelectorMin->setMinimum(0);
	TimeSelectorMin->setMaximum(59);

	auto time_hlayout = new QHBoxLayout(this);
	time_hlayout->addWidget(new QLabel(tr("Hours"), this));
	time_hlayout->addWidget(TimeSelectorHour);
	time_hlayout->addWidget(new QLabel(tr("Minutes"), this));
	time_hlayout->addWidget(TimeSelectorMin);
	time_hlayout->addStretch();
	layout_column1->addLayout(time_hlayout);

	connect(_time_dial, &QDial::valueChanged, [&](int v) // [this]
		{
			_editor->_map_view->getWorld()->time = v;
			_editor->updateLightning();
			_editor->UpdateWorldTime();

			QSignalBlocker TimeHourBlocker(TimeSelectorHour);
			QSignalBlocker TimeminutesBlocker(TimeSelectorMin);

			int ConvertedTime = v * (24 * 60) / MAX_TIME_VALUE;

			int Hour = floor(ConvertedTime / 60);
			int Min = ConvertedTime % 60;

			TimeSelectorHour->setValue(Hour);
			TimeSelectorMin->setValue(Min);
		}
	);

	connect(TimeSelectorHour, &QSpinBox::textChanged, [=](QString)
		{

			int Time = ((TimeSelectorHour->value() * 60) + TimeSelectorMin->value()) * MAX_TIME_VALUE / (23 * 60 + 59);

			_editor->_map_view->getWorld()->time = Time;

			QSignalBlocker TimeHourBlocker(_time_dial);
			_time_dial->setValue(Time);

			_editor->updateLightning();
			_editor->UpdateWorldTime();
		});

	connect(TimeSelectorMin, &QSpinBox::textChanged, [=](QString)
		{
			int Time = ((TimeSelectorHour->value() * 60) + TimeSelectorMin->value()) * MAX_TIME_VALUE / (23 * 60 + 59);

			_editor->_map_view->getWorld()->time = Time;

			QSignalBlocker TimeHourBlocker(_time_dial);
			_time_dial->setValue(Time);

			_editor->updateLightning();
			_editor->UpdateWorldTime();
		});

	// current colors preview
	for (int i = 0; i < NUM_SkyColorNames; ++i)
	{
		std::string color_name = sky_color_names_map.at(i);

		_current_lightning_colors_labels[i] = new QLabel(this);
		QLabel* colorIconLabel = _current_lightning_colors_labels[i];
		QPixmap colorIcon(32, 16);  // Create a 16x16 px pixmap
		// colorIcon.fill(Qt::transparent);  // Transparent background

		// Use QPainter to draw a red square icon
		QPainter painter(&colorIcon);
		painter.setBrush(QBrush(Qt::black));  // Set the brush to red
		painter.setPen(Qt::NoPen);  // No border
		painter.drawRect(0, 0, 32, 16);  // Draw the square
		colorIconLabel->setPixmap(colorIcon);  // Set the pixmap

		// lightningBox_content_layout->addRow(color_name.c_str(), colorIconLabel);
	}
	// current float params preview
	for (int i = 0; i < NUM_SkyFloatParamsNames; ++i)
	{
		_current_lightning_floats_labels[i] = new QLabel("0", this);

		// lightningBox_content_layout->addRow(sky_float_values_names_map.at(i).c_str(), _current_lightning_floats_labels[i]);
	}
	// light params preview
	{
		_river_shallow_alpha_label_label = new QLabel("0", this);
		// lightningBox_content_layout->addRow("Shallow Water Alpha", _river_shallow_alpha_label_label);
		_river_deep_alpha_label = new QLabel("0", this);
		//lightningBox_content_layout->addRow("Deep Water Alpha", _river_deep_alpha_label);
		_ocean_shallow_alpha_label = new QLabel("0", this);
		//lightningBox_content_layout->addRow("Shallow Ocean Alpha", _ocean_shallow_alpha_label);
		_ocean_deep_alpha_label = new QLabel("0", this);
		//lightningBox_content_layout->addRow("Deep Ocean Alpha", _ocean_deep_alpha_label);
		_glow_label = new QLabel("0", this);
		//lightningBox_content_layout->addRow("Glow", _glow_label);
		_highlight_label = new QLabel("0", this);
		//lightningBox_content_layout->addRow("Highlight Sky", _highlight_label);
	}
	///////////////////////////

	layout_column1->addWidget(new QLabel(QObject::tr("Highest Weight Light : "), this));
	_highest_weight_sky_label = new QLabel(QObject::tr("None/Not initialized"), this);
	layout_column1->addWidget(_highest_weight_sky_label);
	// layout_column1->addItem("Highest Weight Light", _highest_weight_sky_label);

	// Light group
	{
		QGroupBox* light_group = new QGroupBox(QObject::tr("Light"), this);
		auto light_layout = new QFormLayout(light_group);

		int index = LIGHT_GLOBAL_DIFFUSE;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = LIGHT_GLOBAL_AMBIENT;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		light_layout->addRow(QObject::tr("Glow"), _glow_label);
		light_layout->addRow(QObject::tr("Highlight Sky"), _highlight_label);

		index = SHADOW_OPACITY;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SKY_UNK_FLOAT_PARAM_4;
		light_layout->addRow("Unknown_float_param4", _current_lightning_floats_labels[index]);

		index = SKY_UNK_FLOAT_PARAM_5;
		light_layout->addRow("Unknown_float_param5", _current_lightning_floats_labels[index]);

		layout_column1->addWidget(light_group);
	}

	// Fog group
	{
		QGroupBox* fog_group = new QGroupBox(QObject::tr("Fog"), this);
		auto fog_layout = new QFormLayout(fog_group);

		int index = SKY_FOG_COLOR;
		fog_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		// TODO density

		index = SKY_FOG_DISTANCE;
		fog_layout->addRow(QObject::tr("Fog Farclip"), _current_lightning_floats_labels[index]);

		index = SKY_FOG_MULTIPLIER;
		fog_layout->addRow(QObject::tr("Fog Nearclip"), _current_lightning_floats_labels[index]);

		layout_column2->addWidget(fog_group);
	}

	// Sky group
	{
		QGroupBox* light_group = new QGroupBox(QObject::tr("Sky"), this);
		auto light_layout = new QFormLayout(light_group);

		int index = SKY_COLOR_TOP;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SKY_COLOR_MIDDLE;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SKY_COLOR_BAND1;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SKY_COLOR_BAND2;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SKY_COLOR_SMOG;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SUN_COLOR;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = SUN_CLOUD_COLOR;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		layout_column2->addWidget(light_group);
	}

	// Clouds group
	{
		QGroupBox* light_group = new QGroupBox(QObject::tr("Clouds"), this);
		auto light_layout = new QFormLayout(light_group);

		int index = CLOUD_EMISSIVE_COLOR;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = CLOUD_LAYER1_AMBIENT_COLOR;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		index = CLOUD_LAYER2_AMBIENT_COLOR;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);

		// Cloud type (params.dbc)

		index = SKY_CELESTIAL_GLOW;
		light_layout->addRow(sky_float_values_names_map.at(index).c_str(), _current_lightning_floats_labels[index]);

		index = SKY_CLOUD_DENSITY;
		light_layout->addRow(sky_float_values_names_map.at(index).c_str(), _current_lightning_floats_labels[index]);

		layout_column3->addWidget(light_group);
	}

	// Water group
	{
		QGroupBox* light_group = new QGroupBox(QObject::tr("Water"), this);
		auto light_layout = new QFormLayout(light_group);

		int index = RIVER_COLOR_LIGHT;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);
		light_layout->addRow(QObject::tr("River Close Alpha"), _river_shallow_alpha_label_label);

		index = RIVER_COLOR_DARK;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);
		light_layout->addRow(QObject::tr("River Far Alpha"), _river_deep_alpha_label);

		index = OCEAN_COLOR_LIGHT;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);
		light_layout->addRow(QObject::tr("Ocean Close Alpha"), _ocean_shallow_alpha_label);


		index = OCEAN_COLOR_DARK;
		light_layout->addRow(QObject::tr(sky_color_names_map.at(index).c_str()), _current_lightning_colors_labels[index]);
		light_layout->addRow(QObject::tr("Ocean Far Alpha"), _ocean_deep_alpha_label);


		layout_column3->addWidget(light_group);
	}

	main_layout->addLayout(layout_column1);
	layout_column1->addStretch();
	main_layout->addLayout(layout_column2);
	layout_column2->addStretch();
	main_layout->addLayout(layout_column3);
	layout_column3->addStretch();

}
